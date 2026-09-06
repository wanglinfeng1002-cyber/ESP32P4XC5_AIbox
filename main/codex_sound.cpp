/* SPDX-License-Identifier: Apache-2.0
 * Codex 提示音输出：Ogg/Opus 内置资源 -> Sila P4+C5 ES8389。
 */

#include "codex_sound.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

#include "codex_ogg_demuxer.h"
#include "boards/sila-p4c5/config.h"
#include "decoder/esp_audio_dec.h"
#include "decoder/impl/esp_opus_dec.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_audio_types.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

namespace {

static const char *TAG = "codex_sound";

static constexpr int kDefaultSampleRate = 16000;
static constexpr int kOutputVolume = 55;
static constexpr int kQueueDepth = 4;
static constexpr uint32_t kTaskStack = 12288;

static constexpr i2c_port_num_t kCodecI2cPort = I2C_NUM_0;
static constexpr gpio_num_t kAudioMclk = AUDIO_I2S_GPIO_MCLK;
static constexpr gpio_num_t kAudioWs = AUDIO_I2S_GPIO_WS;
static constexpr gpio_num_t kAudioBclk = AUDIO_I2S_GPIO_BCLK;
static constexpr gpio_num_t kAudioDout = AUDIO_I2S_GPIO_DOUT;
static constexpr gpio_num_t kAudioPa = AUDIO_CODEC_PA_PIN;
static constexpr gpio_num_t kCodecSda = AUDIO_CODEC_I2C_SDA_PIN;
static constexpr gpio_num_t kCodecScl = AUDIO_CODEC_I2C_SCL_PIN;

extern const uint8_t popup_ogg_start[] asm("_binary_popup_ogg_start");
extern const uint8_t popup_ogg_end[] asm("_binary_popup_ogg_end");
extern const uint8_t success_ogg_start[] asm("_binary_success_ogg_start");
extern const uint8_t success_ogg_end[] asm("_binary_success_ogg_end");
extern const uint8_t exclamation_ogg_start[] asm("_binary_exclamation_ogg_start");
extern const uint8_t exclamation_ogg_end[] asm("_binary_exclamation_ogg_end");
extern const uint8_t vibration_ogg_start[] asm("_binary_vibration_ogg_start");
extern const uint8_t vibration_ogg_end[] asm("_binary_vibration_ogg_end");
extern const uint8_t low_battery_ogg_start[] asm("_binary_low_battery_ogg_start");
extern const uint8_t low_battery_ogg_end[] asm("_binary_low_battery_ogg_end");

struct EmbeddedOgg {
  const uint8_t *start;
  const uint8_t *end;
  const char *name;
};

class CodexOutputCodec {
 public:
  esp_err_t Init() {
    if (ready_) return ESP_OK;

    esp_err_t ret = InitI2c();
    if (ret == ESP_OK) ret = InitI2s();
    if (ret == ESP_OK) ret = InitCodec();
    if (ret != ESP_OK) {
      Deinit();
      return ret;
    }

    ready_ = true;
    ESP_LOGI(TAG, "✅ 提示音输出已初始化");
    return ESP_OK;
  }

  void Deinit() {
    EnableOutput(false);
    if (kAudioPa != GPIO_NUM_NC) {
      gpio_set_level(kAudioPa, 0);
    }
    if (output_dev_) {
      esp_codec_dev_delete(output_dev_);
      output_dev_ = nullptr;
    }
    if (output_codec_if_) {
      audio_codec_delete_codec_if(output_codec_if_);
      output_codec_if_ = nullptr;
    }
    if (output_ctrl_if_) {
      audio_codec_delete_ctrl_if(output_ctrl_if_);
      output_ctrl_if_ = nullptr;
    }
    if (gpio_if_) {
      audio_codec_delete_gpio_if(gpio_if_);
      gpio_if_ = nullptr;
    }
    if (data_if_) {
      audio_codec_delete_data_if(data_if_);
      data_if_ = nullptr;
    }
    if (tx_handle_) {
      if (tx_channel_enabled_) {
        (void)i2s_channel_disable(tx_handle_);
        tx_channel_enabled_ = false;
      }
      i2s_del_channel(tx_handle_);
      tx_handle_ = nullptr;
    }
    if (i2c_bus_) {
      i2c_del_master_bus(i2c_bus_);
      i2c_bus_ = nullptr;
    }
    ready_ = false;
  }

  esp_err_t EnableOutput(bool enable, int sample_rate = kDefaultSampleRate) {
    if (!output_dev_) return ESP_ERR_INVALID_STATE;
    if (enable && output_enabled_ && sample_rate == sample_rate_) return ESP_OK;

    if (output_enabled_) {
      if (kAudioPa != GPIO_NUM_NC) gpio_set_level(kAudioPa, 0);
      int close_ret = esp_codec_dev_close(output_dev_);
      if (close_ret != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "⚠️ 提示音输出关闭失败 ret=%d", close_ret);
        return ESP_FAIL;
      }
      output_enabled_ = false;
      tx_channel_enabled_ = false;
      ESP_LOGI(TAG, "提示音输出已关闭，功放控制已拉低");
    }
    if (!enable) {
      if (kAudioPa != GPIO_NUM_NC) {
        gpio_set_level(kAudioPa, 0);
      }
      return ESP_OK;
    }

    // esp_codec_dev 1.5.11 的 set_fmt 会先关闭 I2S；重新打开前恢复通道，避免重复关闭。
    if (!tx_channel_enabled_) {
      esp_err_t channel_ret = i2s_channel_enable(tx_handle_);
      if (channel_ret != ESP_OK) {
        ESP_LOGE(TAG, "提示音 I2S 恢复失败：%s", esp_err_to_name(channel_ret));
        return channel_ret;
      }
      tx_channel_enabled_ = true;
    }
    esp_codec_dev_sample_info_t fs = {};
    fs.bits_per_sample = 16;
    fs.channel = 2;
    fs.channel_mask = 0;
    fs.sample_rate = (uint32_t)sample_rate;
    fs.mclk_multiple = 0;
    int ret = esp_codec_dev_open(output_dev_, &fs);
    if (ret == ESP_CODEC_DEV_OK) {
      ret = esp_codec_dev_set_out_vol(output_dev_, kOutputVolume);
    }
    if (ret != ESP_CODEC_DEV_OK) {
      esp_codec_dev_close(output_dev_);
      tx_channel_enabled_ = false;
      ESP_LOGE(TAG, "❌ 提示音输出开启失败 ret=%d", ret);
      return ESP_FAIL;
    }

    output_enabled_ = true;
    sample_rate_ = sample_rate;
    if (kAudioPa != GPIO_NUM_NC) {
      gpio_set_level(kAudioPa, 1);
    }
    return ESP_OK;
  }

  bool Write(const uint8_t *pcm, size_t len) {
    if (!output_enabled_ || !output_dev_ || !pcm || len == 0 || (len & 1U)) {
      return false;
    }

    const int16_t *mono = reinterpret_cast<const int16_t *>(pcm);
    const size_t samples = len / sizeof(int16_t);
    stereo_buffer_.resize(samples * 2);
    for (size_t i = 0; i < samples; ++i) {
      stereo_buffer_[2 * i] = mono[i];
      stereo_buffer_[2 * i + 1] = mono[i];
    }

    int ret = esp_codec_dev_write(
        output_dev_, reinterpret_cast<uint8_t *>(stereo_buffer_.data()),
        (int)(stereo_buffer_.size() * sizeof(int16_t)));
    if (ret != ESP_CODEC_DEV_OK) {
      ESP_LOGW(TAG, "⚠️ 提示音 PCM 写入失败 ret=%d", ret);
      return false;
    }
    return true;
  }

 private:
  i2c_master_bus_handle_t i2c_bus_ = nullptr;
  i2s_chan_handle_t tx_handle_ = nullptr;
  const audio_codec_data_if_t *data_if_ = nullptr;
  const audio_codec_ctrl_if_t *output_ctrl_if_ = nullptr;
  const audio_codec_if_t *output_codec_if_ = nullptr;
  const audio_codec_gpio_if_t *gpio_if_ = nullptr;
  esp_codec_dev_handle_t output_dev_ = nullptr;
  bool ready_ = false;
  bool tx_channel_enabled_ = false;
  bool output_enabled_ = false;
  int sample_rate_ = 0;
  std::vector<int16_t> stereo_buffer_;

  esp_err_t InitI2c() {
    i2c_master_bus_config_t cfg = {};
    cfg.i2c_port = kCodecI2cPort;
    cfg.sda_io_num = kCodecSda;
    cfg.scl_io_num = kCodecScl;
    cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    cfg.glitch_ignore_cnt = 7;
    cfg.flags.enable_internal_pullup = 1;
    esp_err_t ret = i2c_new_master_bus(&cfg, &i2c_bus_);
    if (ret != ESP_OK) {
      ESP_LOGE(TAG, "❌ 提示音 I2C 初始化失败: %s", esp_err_to_name(ret));
    }
    return ret;
  }

  esp_err_t InitI2s() {
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear_after_cb = true;
    esp_err_t ret = i2s_new_channel(&chan_cfg, &tx_handle_, nullptr);
    if (ret != ESP_OK) {
      ESP_LOGE(TAG, "❌ 提示音 I2S 通道创建失败: %s", esp_err_to_name(ret));
      return ret;
    }

    i2s_std_config_t std_cfg = {};
    std_cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kDefaultSampleRate);
    std_cfg.slot_cfg.data_bit_width = I2S_DATA_BIT_WIDTH_16BIT;
    std_cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO;
    std_cfg.slot_cfg.slot_mode = I2S_SLOT_MODE_STEREO;
    std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
    std_cfg.slot_cfg.ws_width = I2S_DATA_BIT_WIDTH_16BIT;
    std_cfg.slot_cfg.ws_pol = false;
    std_cfg.slot_cfg.bit_shift = true;
    std_cfg.slot_cfg.left_align = true;
    std_cfg.slot_cfg.big_endian = false;
    std_cfg.slot_cfg.bit_order_lsb = false;
    std_cfg.gpio_cfg.mclk = kAudioMclk;
    std_cfg.gpio_cfg.bclk = kAudioBclk;
    std_cfg.gpio_cfg.ws = kAudioWs;
    std_cfg.gpio_cfg.dout = kAudioDout;
    std_cfg.gpio_cfg.din = I2S_GPIO_UNUSED;

    ret = i2s_channel_init_std_mode(tx_handle_, &std_cfg);
    if (ret == ESP_OK) ret = i2s_channel_enable(tx_handle_);
    if (ret != ESP_OK) {
      ESP_LOGE(TAG, "❌ 提示音 I2S 初始化失败: %s", esp_err_to_name(ret));
      return ret;
    }
    tx_channel_enabled_ = true;
    return ESP_OK;
  }

  esp_err_t InitCodec() {
    audio_codec_i2s_cfg_t i2s_cfg = {};
    i2s_cfg.port = I2S_NUM_0;
    i2s_cfg.rx_handle = nullptr;
    i2s_cfg.tx_handle = tx_handle_;
    i2s_cfg.clk_src = I2S_CLK_SRC_DEFAULT;
    data_if_ = audio_codec_new_i2s_data(&i2s_cfg);
    if (!data_if_) {
      ESP_LOGE(TAG, "❌ 提示音 I2S data_if 创建失败");
      return ESP_ERR_NO_MEM;
    }

    audio_codec_i2c_cfg_t i2c_cfg = {};
    i2c_cfg.port = kCodecI2cPort;
    i2c_cfg.addr = AUDIO_CODEC_ES8389_ADDR;
    i2c_cfg.bus_handle = i2c_bus_;
    output_ctrl_if_ = audio_codec_new_i2c_ctrl(&i2c_cfg);
    gpio_if_ = audio_codec_new_gpio();
    if (!output_ctrl_if_ || !gpio_if_) {
      ESP_LOGE(TAG, "❌ 提示音控制接口创建失败");
      return ESP_ERR_NO_MEM;
    }

    if (kAudioPa != GPIO_NUM_NC) {
      gpio_config_t pa_cfg = {};
      pa_cfg.pin_bit_mask = 1ULL << kAudioPa;
      pa_cfg.mode = GPIO_MODE_OUTPUT;
      esp_err_t pa_ret = gpio_config(&pa_cfg);
      if (pa_ret != ESP_OK) {
        ESP_LOGE(TAG, "❌ 配置 ES8389 功放控制 GPIO 失败：%s",
                 esp_err_to_name(pa_ret));
        return pa_ret;
      }
      gpio_set_level(kAudioPa, 0);
    }

    es8389_codec_cfg_t es8389_cfg = {};
    es8389_cfg.ctrl_if = output_ctrl_if_;
    es8389_cfg.gpio_if = gpio_if_;
    es8389_cfg.codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC;
    es8389_cfg.pa_pin = GPIO_NUM_NC;
    es8389_cfg.master_mode = false;
    es8389_cfg.use_mclk = false;
    es8389_cfg.no_dac_ref = true;
    es8389_cfg.hw_gain.pa_voltage = 5.0;
    es8389_cfg.hw_gain.codec_dac_voltage = 3.3;
    output_codec_if_ = es8389_codec_new(&es8389_cfg);
    if (!output_codec_if_) {
      ESP_LOGE(TAG, "❌ ES8389 提示音 codec 创建失败");
      return ESP_ERR_NO_MEM;
    }

    esp_codec_dev_cfg_t dev_cfg = {};
    dev_cfg.dev_type = ESP_CODEC_DEV_TYPE_OUT;
    dev_cfg.codec_if = output_codec_if_;
    dev_cfg.data_if = data_if_;
    output_dev_ = esp_codec_dev_new(&dev_cfg);
    if (!output_dev_) {
      ESP_LOGE(TAG, "❌ 提示音输出设备创建失败");
      return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
  }
};

QueueHandle_t s_queue = nullptr;
TaskHandle_t s_task = nullptr;
int64_t s_last_play_ms[CODEX_SOUND_COUNT] = {};
portMUX_TYPE s_play_lock = portMUX_INITIALIZER_UNLOCKED;
portMUX_TYPE s_enabled_lock = portMUX_INITIALIZER_UNLOCKED;
bool s_enabled = true;

bool IsSoundEnabled() {
  portENTER_CRITICAL(&s_enabled_lock);
  bool enabled = s_enabled;
  portEXIT_CRITICAL(&s_enabled_lock);
  return enabled;
}

const char *SoundName(codex_sound_id_t sound) {
  switch (sound) {
    case CODEX_SOUND_CONNECT:
      return "连接";
    case CODEX_SOUND_MESSAGE:
      return "消息";
    case CODEX_SOUND_WORKING:
      return "工作";
    case CODEX_SOUND_SUCCESS:
      return "完成";
    case CODEX_SOUND_ERROR:
      return "错误";
    case CODEX_SOUND_AVATAR:
      return "形象";
    case CODEX_SOUND_LOW_QUOTA:
      return "额度";
    default:
      return "未知";
  }
}

int64_t MinIntervalMs(codex_sound_id_t sound) {
  switch (sound) {
    case CODEX_SOUND_WORKING:
      return 10000;
    case CODEX_SOUND_LOW_QUOTA:
      return 60000;
    case CODEX_SOUND_CONNECT:
      return 1500;
    default:
      return 800;
  }
}

EmbeddedOgg SelectOgg(codex_sound_id_t sound) {
  switch (sound) {
    case CODEX_SOUND_SUCCESS:
      return {success_ogg_start, success_ogg_end, "success.ogg"};
    case CODEX_SOUND_ERROR:
      return {exclamation_ogg_start, exclamation_ogg_end, "exclamation.ogg"};
    case CODEX_SOUND_WORKING:
      return {vibration_ogg_start, vibration_ogg_end, "vibration.ogg"};
    case CODEX_SOUND_LOW_QUOTA:
      return {low_battery_ogg_start, low_battery_ogg_end, "low_battery.ogg"};
    case CODEX_SOUND_CONNECT:
    case CODEX_SOUND_MESSAGE:
    case CODEX_SOUND_AVATAR:
    default:
      return {popup_ogg_start, popup_ogg_end, "popup.ogg"};
  }
}

esp_opus_dec_frame_duration_t FrameDuration60ms() {
  return ESP_OPUS_DEC_FRAME_DURATION_60_MS;
}

bool DecodeAndPlay(CodexOutputCodec &codec, const EmbeddedOgg &ogg) {
  if (!ogg.start || !ogg.end || ogg.end <= ogg.start) return false;

  void *decoder = nullptr;
  int decoder_sample_rate = 0;
  bool ok = true;
  std::vector<uint8_t> pcm(4096);

  CodexOggDemuxer demuxer;
  demuxer.OnPacket([&](const uint8_t *data, size_t len, int sample_rate) {
    if (!ok || !data || len == 0) return;
    if (!IsSoundEnabled()) {
      ok = false;
      return;
    }
    if (!decoder) {
      decoder_sample_rate = sample_rate > 0 ? sample_rate : kDefaultSampleRate;
      esp_opus_dec_cfg_t cfg = ESP_OPUS_DEC_CONFIG_DEFAULT();
      cfg.sample_rate = (uint32_t)decoder_sample_rate;
      cfg.channel = ESP_AUDIO_MONO;
      cfg.frame_duration = FrameDuration60ms();
      cfg.self_delimited = false;
      esp_audio_err_t ret = esp_opus_dec_open(&cfg, sizeof(cfg), &decoder);
      if (ret != ESP_AUDIO_ERR_OK || !decoder) {
        ESP_LOGE(TAG, "❌ Opus 解码器创建失败 ret=%d", (int)ret);
        ok = false;
        return;
      }
      if (codec.EnableOutput(true, decoder_sample_rate) != ESP_OK) {
        ok = false;
        return;
      }
    }

    esp_audio_dec_in_raw_t raw = {};
    raw.buffer = const_cast<uint8_t *>(data);
    raw.len = (uint32_t)len;
    esp_audio_dec_out_frame_t out = {};
    out.buffer = pcm.data();
    out.len = (uint32_t)pcm.size();
    esp_audio_dec_info_t info = {};
    esp_audio_err_t ret = esp_opus_dec_decode(decoder, &raw, &out, &info);
    if (ret == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH && out.needed_size > pcm.size()) {
      pcm.resize(out.needed_size);
      raw = {};
      raw.buffer = const_cast<uint8_t *>(data);
      raw.len = (uint32_t)len;
      out = {};
      out.buffer = pcm.data();
      out.len = (uint32_t)pcm.size();
      ret = esp_opus_dec_decode(decoder, &raw, &out, &info);
    }
    if (ret != ESP_AUDIO_ERR_OK) {
      ESP_LOGW(TAG, "⚠️ Opus 解码失败 ret=%d", (int)ret);
      ok = false;
      return;
    }
    if (out.decoded_size > 0 && !codec.Write(out.buffer, out.decoded_size)) {
      ok = false;
    }
  });

  bool parsed = demuxer.Process(ogg.start, (size_t)(ogg.end - ogg.start));
  if (decoder) {
    esp_opus_dec_close(decoder);
  }
  return parsed && ok;
}

void SoundTask(void *) {
  CodexOutputCodec codec;
  bool audio_available = true;
  int64_t next_retry_ms = 0;

  for (;;) {
    codex_sound_id_t sound = CODEX_SOUND_MESSAGE;
    if (xQueueReceive(s_queue, &sound, pdMS_TO_TICKS(500)) != pdTRUE || !IsSoundEnabled()) {
      codec.EnableOutput(false);
      continue;
    }

    int64_t now_ms = esp_timer_get_time() / 1000;
    if (!audio_available && now_ms < next_retry_ms) continue;
    if (codec.Init() != ESP_OK) {
      audio_available = false;
      next_retry_ms = now_ms + 5000;
      ESP_LOGW(TAG, "⚠️ 提示音硬件暂不可用, 5 秒后再试");
      continue;
    }
    audio_available = true;

    EmbeddedOgg ogg = SelectOgg(sound);
    ESP_LOGI(TAG, "🔌 播放提示音：%s (%s)", SoundName(sound), ogg.name);
    if (!DecodeAndPlay(codec, ogg) && IsSoundEnabled()) {
      ESP_LOGW(TAG, "⚠️ 提示音播放失败: %s", SoundName(sound));
    }
  }
}

}  // namespace

extern "C" esp_err_t codex_sound_start(void) {
  if (s_task) return ESP_OK;
  if (!s_queue) {
    s_queue = xQueueCreate(kQueueDepth, sizeof(codex_sound_id_t));
    if (!s_queue) {
      ESP_LOGE(TAG, "❌ 提示音队列创建失败");
      return ESP_ERR_NO_MEM;
    }
  }

  BaseType_t ret = xTaskCreate(SoundTask, "codex_sound", kTaskStack, nullptr, 4, &s_task);
  if (ret != pdPASS) {
    ESP_LOGE(TAG, "❌ 提示音任务创建失败");
    vQueueDelete(s_queue);
    s_queue = nullptr;
    return ESP_ERR_NO_MEM;
  }
  ESP_LOGI(TAG, "✅ 提示音任务已启动");
  return ESP_OK;
}

extern "C" void codex_sound_play(codex_sound_id_t sound) {
  if (sound < 0 || sound >= CODEX_SOUND_COUNT) return;
  if (!s_queue || !s_task) return;
  if (!IsSoundEnabled()) return;

  int64_t now_ms = esp_timer_get_time() / 1000;
  portENTER_CRITICAL(&s_play_lock);
  int64_t last = s_last_play_ms[sound];
  int64_t min_interval = MinIntervalMs(sound);
  if (last > 0 && now_ms - last < min_interval) {
    portEXIT_CRITICAL(&s_play_lock);
    return;
  }
  s_last_play_ms[sound] = now_ms;
  portEXIT_CRITICAL(&s_play_lock);

  if (xQueueSend(s_queue, &sound, 0) != pdTRUE) {
    ESP_LOGW(TAG, "⚠️ 提示音队列满, 丢弃: %s", SoundName(sound));
  }
}

extern "C" void codex_sound_set_enabled(bool enabled) {
  portENTER_CRITICAL(&s_enabled_lock);
  s_enabled = enabled;
  portEXIT_CRITICAL(&s_enabled_lock);
  if (!enabled && s_queue) {
    xQueueReset(s_queue);
  }
  ESP_LOGI(TAG, "⚙️ 提示音已%s", enabled ? "开启" : "关闭");
}

extern "C" bool codex_sound_is_enabled(void) {
  return IsSoundEnabled();
}

extern "C" bool codex_sound_toggle_enabled(void) {
  bool enabled = false;
  portENTER_CRITICAL(&s_enabled_lock);
  s_enabled = !s_enabled;
  enabled = s_enabled;
  portEXIT_CRITICAL(&s_enabled_lock);
  if (!enabled && s_queue) {
    xQueueReset(s_queue);
  }
  ESP_LOGI(TAG, "⚙️ 提示音已%s", enabled ? "开启" : "关闭");
  return enabled;
}
