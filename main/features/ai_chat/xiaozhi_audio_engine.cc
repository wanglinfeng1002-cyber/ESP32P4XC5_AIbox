// -*- coding: utf-8 -*-
#include "xiaozhi_audio_engine.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <sstream>
#include <vector>

#include "app_page_runtime.h"
#include "decoder/impl/esp_opus_dec.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "encoder/impl/esp_opus_enc.h"
#include "esp_ae_rate_cvt.h"
#include "esp_audio_dec.h"
#include "esp_audio_enc.h"
#include "esp_audio_types.h"
#include "esp_afe_sr_iface.h"
#include "esp_afe_sr_models.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wn_iface.h"
#include "esp_wn_models.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "model_path.h"

namespace xiaozhi {
namespace {

static const char *TAG = "xz_audio";

// AIbox 板 ES8389 没接 MCLK，codec 从 BCLK/LRCK 派生内部时钟，
// 16 kHz 是本板 xiaozhi-p4c5 分支实测通过的速率。
static constexpr int kInputSampleRate = 16000;
static constexpr int kOutputSampleRate = 16000;
static constexpr int kEncodeSampleRate = 16000;
static constexpr int kFrameDurationMs = 60;
static constexpr int kInputChannels = 1;
// 范例板是 ES7210 四麦阵列（TDM 4 slot）；AIbox 板是单颗 ES8389 立体声：
// ch0 = 麦克风，ch1 = DAC2→ADC2 硬件回采（AEC 参考）。
static constexpr int kI2sInputSlots = 2;
static constexpr uint16_t kI2sInputChannelMask =
    ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0) | ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1);
// ⚠️ 必须固定取 ch0：ch1 是自己的播放回采，播放时能量更大，
//    若沿用"取最响通道"会把 TTS 输出当成麦克风输入，导致自唤醒。
static constexpr int kI2sMicChannel = 0;
// 🔍 诊断用：另一通道的电平，配合唤醒能量日志判断麦克风到底在哪个通道
static int s_other_ch_avg = 0;
static int s_other_ch_peak = 0;
// 🔍 ADC 输入选择探测开关：定位麦克风接在哪一路时置 1，平时保持 0。
//    置 1 后固件会每次打点轮换 0x72/0x73 的输入选择（5=单端MIC1P / 6=单端MIC2P /
//    1=驱动默认差分），配合电平日志比对。
#ifndef XZ_PROBE_MIC_INPUT
#define XZ_PROBE_MIC_INPUT 0
#endif
static int s_probe_sel = 1;  // 当前 ADC 输入选择，1=驱动默认差分
// ES8389 输出必须与输入同为立体声：两者共用同一组 BCLK/WS，
// 把 TX 改成单声道会让 slot 时序与 RX 不一致。
static constexpr int kI2sOutputSlots = 2;
static constexpr int kOutputVolume = 70;
static constexpr float kInputGain = 30.0f;
static constexpr int kPlaybackQueueDepth = 8;
static constexpr uint32_t kAudioOutputTaskStack = 12288;
static constexpr uint32_t kAudioCaptureTaskStack = 49152;
static constexpr uint32_t kAudioWakeTaskStack = 24576;
static constexpr uint32_t kWakeNetInitTaskStack = 8192;
static constexpr int kWakeFetchTimeoutMs = 80;

// 🔌 AIbox 板音频引脚（来源：本仓库 xiaozhi-p4c5 分支 main/boards/sila-p4c5/config.h，
//    与 mipi_lcd 分支的 main/piano_audio.c 一致）
// ⚠️ 与范例工程的两处硬件差异：
//    1) MCLK 未连线 → 必须 I2S_GPIO_UNUSED 且 codec use_mclk=false；
//    2) 功放使能是 GPIO31，不是范例的 GPIO53——本板 GPIO53 是 C5 的 BOOT
//       释放脚（见 app_init.c），占用它会让 C5 停在下载模式、Wi-Fi 直接不通。
static constexpr gpio_num_t kAudioMclk = GPIO_NUM_NC;
static constexpr gpio_num_t kAudioWs = GPIO_NUM_10;
static constexpr gpio_num_t kAudioBclk = GPIO_NUM_12;
static constexpr gpio_num_t kAudioDin = GPIO_NUM_11;
static constexpr gpio_num_t kAudioDout = GPIO_NUM_9;
static constexpr gpio_num_t kAudioPa = GPIO_NUM_31;
static constexpr gpio_num_t kCodecSda = GPIO_NUM_7;
static constexpr gpio_num_t kCodecScl = GPIO_NUM_8;

esp_opus_enc_frame_duration_t ToEncDuration(int duration_ms) {
  switch (duration_ms) {
    case 5:
      return ESP_OPUS_ENC_FRAME_DURATION_5_MS;
    case 10:
      return ESP_OPUS_ENC_FRAME_DURATION_10_MS;
    case 20:
      return ESP_OPUS_ENC_FRAME_DURATION_20_MS;
    case 40:
      return ESP_OPUS_ENC_FRAME_DURATION_40_MS;
    case 60:
      return ESP_OPUS_ENC_FRAME_DURATION_60_MS;
    case 80:
      return ESP_OPUS_ENC_FRAME_DURATION_80_MS;
    case 100:
      return ESP_OPUS_ENC_FRAME_DURATION_100_MS;
    case 120:
      return ESP_OPUS_ENC_FRAME_DURATION_120_MS;
    default:
      return ESP_OPUS_ENC_FRAME_DURATION_60_MS;
  }
}

esp_opus_dec_frame_duration_t ToDecDuration(int duration_ms) {
  switch (duration_ms) {
    case 5:
      return ESP_OPUS_DEC_FRAME_DURATION_5_MS;
    case 10:
      return ESP_OPUS_DEC_FRAME_DURATION_10_MS;
    case 20:
      return ESP_OPUS_DEC_FRAME_DURATION_20_MS;
    case 40:
      return ESP_OPUS_DEC_FRAME_DURATION_40_MS;
    case 60:
      return ESP_OPUS_DEC_FRAME_DURATION_60_MS;
    case 80:
      return ESP_OPUS_DEC_FRAME_DURATION_80_MS;
    case 100:
      return ESP_OPUS_DEC_FRAME_DURATION_100_MS;
    case 120:
      return ESP_OPUS_DEC_FRAME_DURATION_120_MS;
    default:
      return ESP_OPUS_DEC_FRAME_DURATION_60_MS;
  }
}

esp_ae_rate_cvt_cfg_t MakeRateCvtConfig(int src_rate, int dest_rate,
                                        int channels) {
  esp_ae_rate_cvt_cfg_t cfg = {
      .src_rate = (uint32_t)src_rate,
      .dest_rate = (uint32_t)dest_rate,
      .channel = (uint8_t)channels,
      .bits_per_sample = ESP_AUDIO_BIT16,
      .complexity = 2,
      .perf_type = ESP_AE_RATE_CVT_PERF_TYPE_SPEED,
  };
  return cfg;
}

void LogInternalHeap(const char *stage) {
  ESP_LOGI(TAG, "📊 %s 内部RAM 可用=%u 最大连续=%u", stage,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL |
                                             MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL |
                                                      MALLOC_CAP_8BIT));
}

}  // namespace

class AudioEngine::Codec {
 public:
  esp_err_t Init() {
    // 先把 PA 拉低，后面 codec open 成功再开，避免初始化噪声被放大
    esp_err_t ret = InitPowerAmp();
    if (ret != ESP_OK) {
      return ret;
    }
    ret = InitI2c();
    if (ret != ESP_OK) {
      return ret;
    }
    ret = InitI2s();
    if (ret != ESP_OK) {
      return ret;
    }
    ret = InitCodecDevices();
    if (ret != ESP_OK) {
      return ret;
    }
    ESP_LOGI(TAG, "✅ 小智音频 codec 初始化完成");
    return ESP_OK;
  }

  void Deinit() {
    EnableInput(false);
    EnableOutput(false);
    SetPowerAmp(false);

    if (output_dev_) {
      esp_codec_dev_delete(output_dev_);
      output_dev_ = nullptr;
    }
    if (input_dev_) {
      esp_codec_dev_delete(input_dev_);
      input_dev_ = nullptr;
    }
    if (input_codec_if_) {
      audio_codec_delete_codec_if(input_codec_if_);
      input_codec_if_ = nullptr;
    }
    if (input_ctrl_if_) {
      audio_codec_delete_ctrl_if(input_ctrl_if_);
      input_ctrl_if_ = nullptr;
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
        esp_err_t ret = i2s_channel_disable(tx_handle_);
        if (ret == ESP_OK) {
          tx_channel_enabled_ = false;
        }
      }
      i2s_del_channel(tx_handle_);
      tx_handle_ = nullptr;
    }
    if (rx_handle_) {
      if (rx_channel_enabled_) {
        esp_err_t ret = i2s_channel_disable(rx_handle_);
        if (ret == ESP_OK) {
          rx_channel_enabled_ = false;
        }
      }
      i2s_del_channel(rx_handle_);
      rx_handle_ = nullptr;
    }
    if (i2c_bus_) {
      i2c_del_master_bus(i2c_bus_);
      i2c_bus_ = nullptr;
    }
    ESP_LOGI(TAG, "🧹 小智音频 codec 资源已释放");
  }

  esp_err_t EnableInput(bool enable) {
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (enable == input_enabled_) {
      return ESP_OK;
    }
    if (!input_dev_) {
      return ESP_ERR_INVALID_STATE;
    }
    int ret = ESP_CODEC_DEV_OK;
    if (enable) {
      esp_codec_dev_sample_info_t fs = {
          .bits_per_sample = 16,
          .channel = kI2sInputSlots,
          .channel_mask = kI2sInputChannelMask,
          .sample_rate = kInputSampleRate,
          .mclk_multiple = 0,
      };
      ret = esp_codec_dev_open(input_dev_, &fs);
      if (ret == ESP_CODEC_DEV_OK) {
        ret = esp_codec_dev_set_in_channel_gain(
            input_dev_, kI2sInputChannelMask, kInputGain);
      }
    } else {
      ret = esp_codec_dev_close(input_dev_);
    }
    if (ret != ESP_CODEC_DEV_OK) {
      ESP_LOGE(TAG, "❌ 小智音频输入%s失败 ret=%d",
               enable ? "开启" : "关闭", ret);
      return ESP_FAIL;
    }
    input_enabled_ = enable;
    rx_channel_enabled_ = enable;
    ESP_LOGI(TAG, "🎤 小智音频输入%s ch=%d mask=0x%x gain=%.1f",
             enable ? "开启" : "关闭", enable ? kI2sInputSlots : 0,
             enable ? (int)kI2sInputChannelMask : 0,
             enable ? kInputGain : 0.0f);
    return ESP_OK;
  }

  esp_err_t EnableOutput(bool enable) {
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (enable == output_enabled_) {
      return ESP_OK;
    }
    if (!output_dev_) {
      return ESP_ERR_INVALID_STATE;
    }
    int ret = ESP_CODEC_DEV_OK;
    if (enable) {
      esp_codec_dev_sample_info_t fs = {
          .bits_per_sample = 16,
          .channel = kI2sOutputSlots,
          .channel_mask = 0,
          .sample_rate = kOutputSampleRate,
          .mclk_multiple = 0,
      };
      ret = esp_codec_dev_open(output_dev_, &fs);
      if (ret == ESP_CODEC_DEV_OK) {
        ret = esp_codec_dev_set_out_vol(output_dev_, output_volume_);
      }
      if (ret == ESP_CODEC_DEV_OK) {
        SetPowerAmp(true);
      }
    } else {
      SetPowerAmp(false);
      ret = esp_codec_dev_close(output_dev_);
    }
    if (ret != ESP_CODEC_DEV_OK) {
      ESP_LOGE(TAG, "❌ 小智音频输出%s失败 ret=%d",
               enable ? "开启" : "关闭", ret);
      return ESP_FAIL;
    }
    output_enabled_ = enable;
    tx_channel_enabled_ = enable;
    ESP_LOGI(TAG, "🔊 小智音频输出%s", enable ? "开启" : "关闭");
    return ESP_OK;
  }

  esp_err_t SetOutputVolume(int volume) {
    std::lock_guard<std::mutex> lock(io_mutex_);
    output_volume_ = volume;
    if (!output_enabled_ || !output_dev_) return ESP_OK;
    return esp_codec_dev_set_out_vol(output_dev_, volume) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
  }

  bool Read(std::vector<int16_t> &data) {
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (!input_enabled_ || !input_dev_ || data.empty()) {
      return false;
    }
    int ret = esp_codec_dev_read(input_dev_, data.data(),
                                 data.size() * sizeof(int16_t));
    if (ret != ESP_CODEC_DEV_OK) {
      ESP_LOGW(TAG, "⚠️ 小智麦克风读取失败 ret=%d", ret);
      return false;
    }
    return true;
  }

  // 🔍 麦克风输入选择探测（临时诊断）
  //
  // esp_codec_dev 的 ES8389 驱动把 ADC 输入写死成差分：
  //   es8389_reg.h:190  #define ES8389_ADCL_InputSel ES8389_ADC_INSEL_L_DIFF_MIC1P1N
  // 若本板麦克风是单端接法，差分会把信号共模抵消，只剩噪声——实测正是如此
  //（两通道电平恒定且完全一致，说话无跳变）。这里轮换 0x72 的输入选择位，
  // 配合能量日志判断麦克风究竟接在哪一路。定论后改成固定写死即可。
  //   寄存器格式：0x72 = (输入选择 << 4) | 增益档
  //   输入选择：1=差分MIC1P1N(驱动默认)  5=单端MIC1P  6=单端MIC2P
  //   增益档：0b1100 = 30.5dB
  int ProbeMicInputNext() {
    static const int kSel[] = {5, 6, 1};  // 先试两种单端，最后回到驱动默认差分
    static size_t idx = 0;
    if (!input_dev_) {
      return -1;
    }
    const int sel = kSel[idx];
    idx = (idx + 1) % (sizeof(kSel) / sizeof(kSel[0]));
    const int regv = (sel << 4) | 0x0C;  // 30.5dB
    if (esp_codec_dev_write_reg(input_dev_, 0x72, regv) != ESP_CODEC_DEV_OK) {
      return -1;
    }
    // 右声道同样切一份，便于对照
    (void)esp_codec_dev_write_reg(input_dev_, 0x73, regv);
    return sel;
  }

  bool Write(std::vector<int16_t> &data) {
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (!output_enabled_ || !output_dev_ || data.empty()) {
      return false;
    }
    // 上层解码出来是单声道，而 I2S/codec 按立体声配置（见 kI2sOutputSlots），
    // 这里把同一路样本复制到左右声道再写入。
    output_stereo_buffer_.resize(data.size() * 2);
    for (size_t i = 0; i < data.size(); ++i) {
      output_stereo_buffer_[i * 2] = data[i];
      output_stereo_buffer_[i * 2 + 1] = data[i];
    }
    int ret = esp_codec_dev_write(output_dev_, output_stereo_buffer_.data(),
                                  output_stereo_buffer_.size() * sizeof(int16_t));
    if (ret != ESP_CODEC_DEV_OK) {
      ESP_LOGW(TAG, "⚠️ 小智扬声器写入失败 ret=%d", ret);
      return false;
    }
    return true;
  }

 private:
  i2c_master_bus_handle_t i2c_bus_ = nullptr;
  i2s_chan_handle_t tx_handle_ = nullptr;
  i2s_chan_handle_t rx_handle_ = nullptr;
  const audio_codec_data_if_t *data_if_ = nullptr;
  const audio_codec_ctrl_if_t *output_ctrl_if_ = nullptr;
  const audio_codec_if_t *output_codec_if_ = nullptr;
  const audio_codec_ctrl_if_t *input_ctrl_if_ = nullptr;
  const audio_codec_if_t *input_codec_if_ = nullptr;
  const audio_codec_gpio_if_t *gpio_if_ = nullptr;
  esp_codec_dev_handle_t output_dev_ = nullptr;
  esp_codec_dev_handle_t input_dev_ = nullptr;
  bool input_enabled_ = false;
  bool output_enabled_ = false;
  int output_volume_ = kOutputVolume;
  bool tx_channel_enabled_ = false;
  bool rx_channel_enabled_ = false;
  std::vector<int16_t> output_stereo_buffer_;
  std::mutex io_mutex_;

  // PA_CTRL 高有效。上电先拉低，等 codec open 成功后再开，避免初始化噪声被放大成"砰"。
  esp_err_t InitPowerAmp() {
    if (kAudioPa == GPIO_NUM_NC) {
      return ESP_OK;
    }
    // 不用指定初始化：gpio_config_t 在 P4 上还有 hys_ctrl_mode 字段，
    // C++ 下会触发 -Wmissing-field-initializers
    gpio_config_t cfg = {};
    cfg.pin_bit_mask = 1ULL << kAudioPa;
    cfg.mode = GPIO_MODE_OUTPUT;
    cfg.pull_up_en = GPIO_PULLUP_DISABLE;
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    cfg.intr_type = GPIO_INTR_DISABLE;
    esp_err_t ret = gpio_config(&cfg);
    if (ret != ESP_OK) {
      ESP_LOGE(TAG, "❌ 小智音频 PA_CTRL 配置失败: %s", esp_err_to_name(ret));
      return ret;
    }
    return gpio_set_level(kAudioPa, 0);
  }

  static void SetPowerAmp(bool on) {
    if (kAudioPa != GPIO_NUM_NC) {
      gpio_set_level(kAudioPa, on ? 1 : 0);
    }
  }

  esp_err_t InitI2c() {
    i2c_master_bus_config_t cfg = {
        .i2c_port = I2C_NUM_1,
        .sda_io_num = kCodecSda,
        .scl_io_num = kCodecScl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags =
            {
                .enable_internal_pullup = 1,
                .allow_pd = 0,
            },
    };
    esp_err_t ret = i2c_new_master_bus(&cfg, &i2c_bus_);
    if (ret != ESP_OK) {
      ESP_LOGE(TAG, "❌ 小智音频 I2C 初始化失败: %s", esp_err_to_name(ret));
    }
    return ret;
  }

  esp_err_t InitI2s() {
    i2s_chan_config_t chan_cfg = {
        .id = I2S_NUM_0,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = 6,
        .dma_frame_num = 240,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = false,
        .allow_pd = false,
        .intr_priority = 0,
    };
    esp_err_t ret = i2s_new_channel(&chan_cfg, &tx_handle_, &rx_handle_);
    if (ret != ESP_OK) {
      ESP_LOGE(TAG, "❌ 小智音频 I2S 通道创建失败: %s", esp_err_to_name(ret));
      return ret;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg =
            {
                .sample_rate_hz = kOutputSampleRate,
                .clk_src = I2S_CLK_SRC_DEFAULT,
                .ext_clk_freq_hz = 0,
                .mclk_multiple = I2S_MCLK_MULTIPLE_256,
                .bclk_div = 8,
            },
        .slot_cfg =
            {
                .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
                .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
                .slot_mode = I2S_SLOT_MODE_STEREO,
                .slot_mask = I2S_STD_SLOT_BOTH,
                .ws_width = I2S_DATA_BIT_WIDTH_16BIT,
                .ws_pol = false,
                .bit_shift = true,
                .left_align = true,
                .big_endian = false,
                .bit_order_lsb = false,
            },
        .gpio_cfg =
            {
                .mclk = kAudioMclk,
                .bclk = kAudioBclk,
                .ws = kAudioWs,
                .dout = kAudioDout,
                .din = kAudioDin,
                .invert_flags =
                    {
                        .mclk_inv = false,
                        .bclk_inv = false,
                        .ws_inv = false,
                    },
            },
    };

    // ES8389 是单颗双工 codec：收发共用同一组 BCLK/WS，收发都用同一份 STD 配置
    ret = i2s_channel_init_std_mode(tx_handle_, &std_cfg);
    if (ret == ESP_OK) {
      ret = i2s_channel_init_std_mode(rx_handle_, &std_cfg);
    }
    if (ret == ESP_OK) {
      ret = i2s_channel_enable(tx_handle_);
      if (ret == ESP_OK) {
        tx_channel_enabled_ = true;
      }
    }
    if (ret == ESP_OK) {
      ret = i2s_channel_enable(rx_handle_);
      if (ret == ESP_OK) {
        rx_channel_enabled_ = true;
      }
    }
    if (ret != ESP_OK) {
      ESP_LOGE(TAG, "❌ 小智音频 I2S 初始化失败: %s", esp_err_to_name(ret));
      return ret;
    }
    ESP_LOGI(TAG, "✅ 小智音频 I2S 通道已创建");
    return ESP_OK;
  }

  esp_err_t InitCodecDevices() {
    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = I2S_NUM_0,
        .rx_handle = rx_handle_,
        .tx_handle = tx_handle_,
        .clk_src = I2S_CLK_SRC_DEFAULT,
    };
    data_if_ = audio_codec_new_i2s_data(&i2s_cfg);
    if (!data_if_) {
      ESP_LOGE(TAG, "❌ 小智音频 I2S data_if 创建失败");
      return ESP_ERR_NO_MEM;
    }

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = I2C_NUM_1,
        .addr = ES8389_CODEC_DEFAULT_ADDR,
        .bus_handle = i2c_bus_,
    };
    output_ctrl_if_ = audio_codec_new_i2c_ctrl(&i2c_cfg);
    gpio_if_ = audio_codec_new_gpio();
    if (!output_ctrl_if_ || !gpio_if_) {
      ESP_LOGE(TAG, "❌ 小智音频 codec 控制接口创建失败");
      return ESP_ERR_NO_MEM;
    }

    // AIbox 板只有一颗 ES8389，同时做 DAC 和 ADC，输入输出共用一个 codec_if
    es8389_codec_cfg_t es8389_cfg = {};
    es8389_cfg.ctrl_if = output_ctrl_if_;
    es8389_cfg.gpio_if = gpio_if_;
    es8389_cfg.codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH;
    // PA 不交给 codec 驱动：由 EnableOutput() 在 open 成功后再拉高，避免上电爆音
    es8389_cfg.pa_pin = GPIO_NUM_NC;
    es8389_cfg.pa_reverted = false;
    es8389_cfg.master_mode = false;  // P4 出 BCLK/LRCK，codec 作从机
    es8389_cfg.use_mclk = false;     // 本板 MCLK 未连线
    es8389_cfg.digital_mic = false;
    es8389_cfg.invert_mclk = false;
    es8389_cfg.invert_sclk = false;
    // ⚠️ 时钟比例：本板无 MCLK，ES8389 从 BCLK 派生内部时钟。驱动按
    //      mclk_fre = sample_rate * bits * (no_dac_ref ? 2 : 4)
    //    反推 BCLK 并据此写 ADC 采样时钟寄存器（0x21/0x22/0x26）。
    //    我们的 I2S 是 STEREO 两 slot，实际 BCLK = 16000*16*2 = 512kHz；
    //    若 no_dac_ref=false 驱动会按 1024kHz 配置，ADC 时钟差 2 倍 → 录音全是
    //    底噪（实测两通道 peak 恒在 130~350，说话无跳变）。DAC 不走这个比例，
    //    所以放音一直正常，只有录音坏掉。
    //    置 true 后乘数为 2，命中系数表 {32, 512000, 16000} 那一行。
    //    代价是关掉 DAC→ADC 硬件回采参考，本工程 AFE 未启用 AEC，不受影响。
    es8389_cfg.no_dac_ref = true;
    es8389_cfg.hw_gain.pa_voltage = 5.0;
    es8389_cfg.hw_gain.codec_dac_voltage = 3.3;
    output_codec_if_ = es8389_codec_new(&es8389_cfg);
    if (!output_codec_if_) {
      ESP_LOGE(TAG, "❌ ES8389 codec 创建失败");
      return ESP_ERR_NO_MEM;
    }

    esp_codec_dev_cfg_t dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = output_codec_if_,
        .data_if = data_if_,
    };
    output_dev_ = esp_codec_dev_new(&dev_cfg);
    if (!output_dev_) {
      ESP_LOGE(TAG, "❌ 小智输出设备创建失败");
      return ESP_ERR_NO_MEM;
    }

    dev_cfg.dev_type = ESP_CODEC_DEV_TYPE_IN;
    input_dev_ = esp_codec_dev_new(&dev_cfg);
    if (!input_dev_) {
      ESP_LOGE(TAG, "❌ 小智输入设备创建失败");
      return ESP_ERR_NO_MEM;
    }

    // 输入输出共用同一颗 codec：任一路 close 时不能顺手把整颗 codec 关掉
    esp_codec_set_disable_when_closed(output_dev_, false);
    esp_codec_set_disable_when_closed(input_dev_, false);
    return ESP_OK;
  }
};

struct AudioEngine::Impl {
  std::unique_ptr<Codec> codec;
  MqttProtocol *protocol = nullptr;
  QueueHandle_t playback_queue = nullptr;
  TaskHandle_t capture_task = nullptr;
  TaskHandle_t wake_task = nullptr;
  TaskHandle_t output_task = nullptr;
  std::mutex mutex;
  std::function<void(const std::string &)> wake_callback;
  void *opus_encoder = nullptr;
  void *opus_decoder = nullptr;
  srmodel_list_t *wake_models = nullptr;
  afe_config_t *afe_config = nullptr;
  const esp_afe_sr_iface_t *afe_iface = nullptr;
  esp_afe_sr_data_t *afe_data = nullptr;
  esp_ae_rate_cvt_handle_t input_resampler = nullptr;
  esp_ae_rate_cvt_handle_t output_resampler = nullptr;
  std::vector<std::string> wake_words;
  bool started = false;
  bool stopping = false;
  bool capture_running = false;
  bool wake_running = false;
  uint32_t playback_abort_epoch = 0;
  int encoder_frame_samples = 0;
  int encoder_out_bytes = 0;
  int decoder_sample_rate = 0;
  int decoder_frame_duration = kFrameDurationMs;
  int decoder_frame_samples = 0;
  int last_capture_channel = 0;
  int last_capture_avg = 0;
  int last_capture_peak = 0;
  int last_wake_channel = 0;
  int last_wake_avg = 0;
  int last_wake_peak = 0;
  std::vector<int16_t> input_raw_buffer;
  std::vector<int16_t> input_source_buffer;
  std::vector<int16_t> input_resample_buffer;
  std::vector<uint8_t> encode_buffer;

  ~Impl() { Stop(); }

  struct WakeNetInitContext {
    Impl *self;
    SemaphoreHandle_t done;
    esp_err_t result;
  };

  esp_err_t Start(MqttProtocol *target_protocol) {
    std::lock_guard<std::mutex> lock(mutex);
    if (started) {
      protocol = target_protocol;
      return ESP_OK;
    }
    if (!target_protocol) {
      return ESP_ERR_INVALID_ARG;
    }

    protocol = target_protocol;
    stopping = false;
    codec.reset(new Codec());
    esp_err_t ret = codec->Init();
    if (ret != ESP_OK) {
      codec.reset();
      return ret;
    }

    ret = OpenEncoder();
    if (ret == ESP_OK) {
      ret = OpenDecoder(kOutputSampleRate, kFrameDurationMs);
    }
    if (ret == ESP_OK) {
      ret = OpenInputResampler();
    }
    if (ret != ESP_OK) {
      CleanupLocked();
      return ret;
    }

    playback_queue = xQueueCreate(kPlaybackQueueDepth, sizeof(AudioPacket *));
    if (!playback_queue) {
      ESP_LOGE(TAG, "❌ 小智播放队列创建失败");
      CleanupLocked();
      return ESP_ERR_NO_MEM;
    }

    BaseType_t ok =
        xTaskCreateWithCaps(OutputTaskEntry, "xz_audio_out",
                            kAudioOutputTaskStack, this, 4, &output_task,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
      ESP_LOGE(TAG, "❌ 小智播放任务创建失败");
      CleanupLocked();
      return ESP_ERR_NO_MEM;
    }
    app_page_runtime_track_task(APP_PAGE_AI_CHAT, "xz_audio_out",
                                output_task);

    started = true;
    ESP_LOGI(TAG, "✅ 小智音频引擎已启动");
    return ESP_OK;
  }

  void Stop() {
    StopWakeDetection();
    StopCapture();

    QueueHandle_t queue = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (!started && !codec) {
        return;
      }
      stopping = true;
      queue = playback_queue;
    }
    if (queue) {
      AudioPacket *packet = nullptr;
      xQueueSend(queue, &packet, 0);
    }

    WaitTaskExit(&output_task, 2000);

    std::lock_guard<std::mutex> lock(mutex);
    CleanupLocked();
    protocol = nullptr;
    started = false;
    stopping = false;
    ESP_LOGI(TAG, "🧹 小智音频引擎已停止");
  }

  esp_err_t StartCapture() {
    StopWakeDetection();

    std::lock_guard<std::mutex> lock(mutex);
    if (!started || !codec || !protocol) {
      return ESP_ERR_INVALID_STATE;
    }
    if (capture_task) {
      return ESP_OK;
    }
    if (opus_encoder) {
      esp_opus_enc_reset(opus_encoder);
    }
    ResetInputResampler();
    capture_running = true;
    BaseType_t ok =
        xTaskCreateWithCaps(CaptureTaskEntry, "xz_audio_in",
                            kAudioCaptureTaskStack, this, 6, &capture_task,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
      capture_running = false;
      ESP_LOGE(TAG, "❌ 小智录音任务创建失败");
      return ESP_ERR_NO_MEM;
    }
    app_page_runtime_track_task(APP_PAGE_AI_CHAT, "xz_audio_in",
                                capture_task);
    ESP_LOGI(TAG, "🎤 小智录音任务已启动");
    return ESP_OK;
  }

  void StopCapture() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      capture_running = false;
    }
    WaitTaskExit(&capture_task, 2000);
  }

  void AbortPlayback() {
    QueueHandle_t queue = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (!started || !playback_queue) {
        return;
      }
      ++playback_abort_epoch;
      queue = playback_queue;
    }

    bool keep_stop_sentinel = false;
    if (queue) {
      AudioPacket *raw = nullptr;
      while (xQueueReceive(queue, &raw, 0) == pdTRUE) {
        if (raw) {
          delete raw;
        } else {
          keep_stop_sentinel = true;
        }
      }
      if (keep_stop_sentinel) {
        AudioPacket *stop_packet = nullptr;
        (void)xQueueSend(queue, &stop_packet, 0);
      }
    }

    {
      std::lock_guard<std::mutex> lock(mutex);
      if (codec) {
        (void)codec->EnableOutput(false);
      }
    }
    ESP_LOGI(TAG, "🛑 小智播放队列已清空");
  }

  esp_err_t StartWakeDetection(std::function<void(const std::string &)> callback) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (!started || !codec) {
        return ESP_ERR_INVALID_STATE;
      }
      if (capture_running) {
        ESP_LOGW(TAG, "⚠️ 小智录音进行中，暂不启动语音唤醒监听");
        return ESP_ERR_INVALID_STATE;
      }
      if (wake_task) {
        wake_callback = callback;
        return ESP_OK;
      }
    }

    esp_err_t ret = EnsureWakeNet();
    if (ret != ESP_OK) {
      return ret;
    }

    std::lock_guard<std::mutex> lock(mutex);
    if (!started || !codec || capture_running) {
      return ESP_ERR_INVALID_STATE;
    }
    wake_callback = callback;
    ResetInputResampler();
    if (afe_iface && afe_data) {
      // 🔄 开始新一轮唤醒待机前清空旧帧，避免残留音频影响 WakeNet。
      afe_iface->reset_buffer(afe_data);
    }
    wake_running = true;
    BaseType_t ok =
        xTaskCreateWithCaps(WakeTaskEntry, "xz_voice_wake",
                            kAudioWakeTaskStack, this, 5, &wake_task,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
      wake_running = false;
      wake_callback = nullptr;
      ESP_LOGE(TAG, "❌ 小智语音唤醒监听任务创建失败");
      return ESP_ERR_NO_MEM;
    }
    app_page_runtime_track_task(APP_PAGE_AI_CHAT, "xz_voice_wake",
                                wake_task);
    ESP_LOGI(TAG, "🎤 小智语音唤醒监听已启动");
    return ESP_OK;
  }

  void StopWakeDetection() {
    TaskHandle_t current = xTaskGetCurrentTaskHandle();
    TaskHandle_t target = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex);
      wake_running = false;
      target = wake_task;
    }

    if (target && target != current) {
      WaitTaskExit(&wake_task, 1500);
    }

    std::lock_guard<std::mutex> lock(mutex);
    if (afe_iface && afe_data) {
      afe_iface->reset_buffer(afe_data);
    }
    wake_callback = nullptr;
  }

  void PushIncomingAudio(std::unique_ptr<AudioPacket> packet) {
    if (!packet || packet->payload.empty()) {
      return;
    }
    QueueHandle_t queue = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (!started || stopping || !playback_queue) {
        return;
      }
      queue = playback_queue;
    }

    AudioPacket *raw = packet.release();
    if (xQueueSend(queue, &raw, 0) != pdTRUE) {
      ESP_LOGW(TAG, "⚠️ 小智播放队列已满，丢弃一帧音频");
      delete raw;
    }
  }

  bool IsStarted() const { return started; }

  bool PlaybackAborted(uint32_t epoch) {
    std::lock_guard<std::mutex> lock(mutex);
    return stopping || epoch != playback_abort_epoch;
  }

  esp_err_t OpenEncoder() {
    esp_opus_enc_config_t cfg = {
        .sample_rate = kEncodeSampleRate,
        .channel = ESP_AUDIO_MONO,
        .bits_per_sample = ESP_AUDIO_BIT16,
        .bitrate = ESP_OPUS_BITRATE_AUTO,
        .frame_duration = ToEncDuration(kFrameDurationMs),
        .application_mode = ESP_OPUS_ENC_APPLICATION_AUDIO,
        .complexity = 0,
        .enable_fec = false,
        .enable_dtx = true,
        .enable_vbr = true,
    };
    esp_audio_err_t ret = esp_opus_enc_open(&cfg, sizeof(cfg), &opus_encoder);
    if (ret != ESP_AUDIO_ERR_OK || !opus_encoder) {
      ESP_LOGE(TAG, "❌ 小智 Opus 编码器创建失败 ret=%d", ret);
      return ESP_FAIL;
    }
    int in_bytes = 0;
    int out_bytes = 0;
    ret = esp_opus_enc_get_frame_size(opus_encoder, &in_bytes, &out_bytes);
    if (ret != ESP_AUDIO_ERR_OK || in_bytes <= 0 || out_bytes <= 0) {
      ESP_LOGE(TAG, "❌ 小智 Opus 编码帧参数获取失败 ret=%d", ret);
      return ESP_FAIL;
    }
    encoder_frame_samples = in_bytes / sizeof(int16_t);
    encoder_out_bytes = out_bytes;
    ESP_LOGI(TAG, "✅ 小智 Opus 编码器就绪 samples=%d out=%d",
             encoder_frame_samples, encoder_out_bytes);
    return ESP_OK;
  }

  esp_err_t OpenDecoder(int sample_rate, int frame_duration) {
    if (opus_decoder) {
      esp_opus_dec_close(opus_decoder);
      opus_decoder = nullptr;
    }
    if (output_resampler) {
      esp_ae_rate_cvt_close(output_resampler);
      output_resampler = nullptr;
    }

    esp_opus_dec_cfg_t cfg = {
        .sample_rate = (uint32_t)sample_rate,
        .channel = ESP_AUDIO_MONO,
        .frame_duration = ToDecDuration(frame_duration),
        .self_delimited = false,
    };
    esp_audio_err_t ret = esp_opus_dec_open(&cfg, sizeof(cfg), &opus_decoder);
    if (ret != ESP_AUDIO_ERR_OK || !opus_decoder) {
      ESP_LOGE(TAG, "❌ 小智 Opus 解码器创建失败 ret=%d", ret);
      return ESP_FAIL;
    }
    decoder_sample_rate = sample_rate;
    decoder_frame_duration = frame_duration;
    decoder_frame_samples = sample_rate / 1000 * frame_duration;

    if (sample_rate != kOutputSampleRate) {
      esp_ae_rate_cvt_cfg_t cvt =
          MakeRateCvtConfig(sample_rate, kOutputSampleRate, 1);
      esp_ae_err_t cvt_ret = esp_ae_rate_cvt_open(&cvt, &output_resampler);
      if (cvt_ret != ESP_AE_ERR_OK || !output_resampler) {
        ESP_LOGE(TAG, "❌ 小智输出重采样器创建失败 ret=%d", cvt_ret);
        return ESP_FAIL;
      }
    }
    ESP_LOGI(TAG, "✅ 小智 Opus 解码器就绪 sr=%d dur=%d", sample_rate,
             frame_duration);
    return ESP_OK;
  }

  esp_err_t OpenInputResampler() {
    if (kInputSampleRate == kEncodeSampleRate) {
      return ESP_OK;
    }
    esp_ae_rate_cvt_cfg_t cfg =
        MakeRateCvtConfig(kInputSampleRate, kEncodeSampleRate, kInputChannels);
    esp_ae_err_t ret = esp_ae_rate_cvt_open(&cfg, &input_resampler);
    if (ret != ESP_AE_ERR_OK || !input_resampler) {
      ESP_LOGE(TAG, "❌ 小智输入重采样器创建失败 ret=%d", ret);
      return ESP_FAIL;
    }
    return ESP_OK;
  }

  int ExtractBestMicChannel(const std::vector<int16_t> &raw, int frame_samples,
                            std::vector<int16_t> &mono, int *avg_out,
                            int *peak_out) {
    if (frame_samples <= 0 ||
        raw.size() < (size_t)frame_samples * kI2sInputSlots) {
      return 0;
    }

    // 范例板是四麦阵列，靠"取最响通道"选麦；本板 ES8389 只有两个通道，
    // 约定 ch0=麦克风、ch1=DAC 回采参考，所以固定取 ch0，避免播放时选到回采。
    // 🔍 诊断：两个通道的电平都统计出来。麦克风到底在哪个通道是逐板不同的
    //    （RoBot 板与 10 寸板的回采行为就相反），必须实测而不是照搬约定。
    const int best_channel = kI2sMicChannel;
    int64_t sum_abs = 0;
    int best_peak = 0;
    int64_t other_sum = 0;
    int other_peak = 0;
    const int other_channel = (kI2sMicChannel == 0) ? 1 : 0;
    for (int i = 0; i < frame_samples; ++i) {
      int value = std::abs((int)raw[(size_t)i * kI2sInputSlots + best_channel]);
      sum_abs += value;
      best_peak = std::max(best_peak, value);
      if (kI2sInputSlots > 1) {
        int o = std::abs((int)raw[(size_t)i * kI2sInputSlots + other_channel]);
        other_sum += o;
        other_peak = std::max(other_peak, o);
      }
    }
    const int best_avg = (int)(sum_abs / frame_samples);
    s_other_ch_avg = (int)(other_sum / frame_samples);
    s_other_ch_peak = other_peak;

    mono.assign(frame_samples, 0);
    for (int i = 0; i < frame_samples; ++i) {
      mono[i] = raw[(size_t)i * kI2sInputSlots + best_channel];
    }
    if (avg_out) {
      *avg_out = std::max(best_avg, 0);
    }
    if (peak_out) {
      *peak_out = best_peak;
    }
    return best_channel;
  }

  bool ReadMonoFrame(std::vector<int16_t> &mono) {
    if (!codec || encoder_frame_samples <= 0 ||
        (kInputSampleRate != kEncodeSampleRate && !input_resampler)) {
      return false;
    }
    if (codec->EnableInput(true) != ESP_OK) {
      return false;
    }

    const int source_samples =
        encoder_frame_samples * kInputSampleRate / kEncodeSampleRate;
    input_raw_buffer.resize(source_samples * kI2sInputSlots);
    if (!codec->Read(input_raw_buffer)) {
      return false;
    }
    int input_avg = 0;
    int input_peak = 0;
    int input_channel = ExtractBestMicChannel(input_raw_buffer, source_samples,
                                              input_source_buffer, &input_avg,
                                              &input_peak);

    // 与 xiaozhi-p4c5 的 ReadAudioData 一致：同采样率直接使用 PCM，不依赖重采样器。
    if (kInputSampleRate == kEncodeSampleRate) {
      mono = input_source_buffer;
      last_capture_channel = input_channel;
      last_capture_avg = input_avg;
      last_capture_peak = input_peak;
      return true;
    }

    uint32_t out_samples = 0;
    if (esp_ae_rate_cvt_get_max_out_sample_num(input_resampler, source_samples,
                                               &out_samples) != ESP_AE_ERR_OK ||
        out_samples == 0) {
      return false;
    }
    input_resample_buffer.resize(out_samples * kInputChannels);
    uint32_t actual = out_samples;
    esp_ae_err_t ret = esp_ae_rate_cvt_process(
        input_resampler, (esp_ae_sample_t)input_source_buffer.data(), source_samples,
        (esp_ae_sample_t)input_resample_buffer.data(), &actual);
    if (ret != ESP_AE_ERR_OK || actual == 0) {
      ESP_LOGW(TAG, "⚠️ 小智输入重采样失败 ret=%d", ret);
      return false;
    }

    mono.assign(encoder_frame_samples, 0);
    const int copy_samples =
        std::min<int>(encoder_frame_samples, (int)actual);
    for (int i = 0; i < copy_samples; ++i) {
      mono[i] = input_resample_buffer[i * kInputChannels];
    }
    last_capture_channel = input_channel;
    last_capture_avg = input_avg;
    last_capture_peak = input_peak;
    return true;
  }

  bool ReadWakeWordFrame(std::vector<int16_t> &frame, int frame_samples,
                         int feed_channels) {
    if (!codec || frame_samples <= 0 || feed_channels <= 0 ||
        (kInputSampleRate != kEncodeSampleRate && !input_resampler)) {
      return false;
    }
    if (codec->EnableInput(true) != ESP_OK) {
      return false;
    }

    const int source_samples =
        frame_samples * kInputSampleRate / kEncodeSampleRate;
    input_raw_buffer.resize(source_samples * kI2sInputSlots);
    if (!codec->Read(input_raw_buffer)) {
      return false;
    }
    int input_avg = 0;
    int input_peak = 0;
    int input_channel = ExtractBestMicChannel(input_raw_buffer, source_samples,
                                              input_source_buffer, &input_avg,
                                              &input_peak);

    // 16 kHz 麦克风直通 WakeNet，保留既有 AFE 喂入通道布局。
    if (kInputSampleRate == kEncodeSampleRate) {
      frame.resize(frame_samples * feed_channels);
      for (int i = 0; i < frame_samples; ++i) {
        for (int ch = 0; ch < feed_channels; ++ch) {
          frame[i * feed_channels + ch] = input_source_buffer[i];
        }
      }
      last_wake_channel = input_channel;
      last_wake_avg = input_avg;
      last_wake_peak = input_peak;
      return true;
    }

    uint32_t out_samples = 0;
    if (esp_ae_rate_cvt_get_max_out_sample_num(input_resampler, source_samples,
                                               &out_samples) != ESP_AE_ERR_OK ||
        out_samples == 0) {
      return false;
    }
    input_resample_buffer.resize(out_samples * kInputChannels);
    uint32_t actual = out_samples;
    esp_ae_err_t ret = esp_ae_rate_cvt_process(
        input_resampler, (esp_ae_sample_t)input_source_buffer.data(), source_samples,
        (esp_ae_sample_t)input_resample_buffer.data(), &actual);
    if (ret != ESP_AE_ERR_OK || actual == 0) {
      ESP_LOGW(TAG, "⚠️ 小智唤醒输入重采样失败 ret=%d", ret);
      return false;
    }

    const int copy_samples = std::min<int>(frame_samples, (int)actual);
    frame.assign(frame_samples * feed_channels, 0);
    for (int i = 0; i < copy_samples; ++i) {
      int16_t sample = input_resample_buffer[i * kInputChannels];
      for (int ch = 0; ch < feed_channels; ++ch) {
        frame[i * feed_channels + ch] = sample;
      }
    }
    last_wake_channel = input_channel;
    last_wake_avg = input_avg;
    last_wake_peak = input_peak;
    return true;
  }

  void ResetInputResampler() {
    if (input_resampler) {
      esp_ae_rate_cvt_reset(input_resampler);
    }
  }

  esp_err_t EnsureWakeNet() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (afe_iface && afe_data && wake_models) {
        return ESP_OK;
      }
    }

    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    if (!done) {
      ESP_LOGE(TAG, "❌ 小智 AFE 唤醒初始化同步量创建失败");
      return ESP_ERR_NO_MEM;
    }

    WakeNetInitContext ctx = {
        .self = this,
        .done = done,
        .result = ESP_FAIL,
    };
    LogInternalHeap("小智 AFE 初始化任务创建前");
    BaseType_t ok =
        xTaskCreateWithCaps(WakeNetInitTaskEntry, "xz_afe_init",
                            kWakeNetInitTaskStack, &ctx, 7, nullptr,
                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
      // 🧠 内部 RAM 紧张时，AFE 初始化改用 PSRAM 栈，避免语音唤醒直接不可用。
      LogInternalHeap("小智 AFE 内部栈创建失败后");
      ESP_LOGW(TAG, "⚠️ 小智 AFE 内部栈任务创建失败，改用 PSRAM 栈");
      ok = xTaskCreateWithCaps(WakeNetInitTaskEntry, "xz_afe_init_ps",
                               kWakeNetInitTaskStack, &ctx, 7, nullptr,
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (ok != pdPASS) {
      vSemaphoreDelete(done);
      LogInternalHeap("小智 AFE 初始化任务创建失败后");
      ESP_LOGE(TAG, "❌ 小智 AFE 唤醒初始化任务创建失败");
      return ESP_ERR_NO_MEM;
    }

    xSemaphoreTake(done, portMAX_DELAY);
    vSemaphoreDelete(done);
    return ctx.result;
  }

  esp_err_t EnsureWakeNetInWorkerTask() {
    std::lock_guard<std::mutex> lock(mutex);
    if (afe_iface && afe_data && wake_models) {
      return ESP_OK;
    }

    DeinitWakeNetLocked();
    ESP_LOGI(TAG, "🎤 加载小智唤醒词模型分区: model");
    wake_models = esp_srmodel_init("model");
    if (!wake_models || wake_models->num <= 0) {
      ESP_LOGE(TAG, "❌ 小智唤醒词模型加载失败，请确认已完整烧录 model 分区");
      DeinitWakeNetLocked();
      return ESP_ERR_NOT_FOUND;
    }

    char *wakenet_model = esp_srmodel_filter(wake_models, ESP_WN_PREFIX, NULL);
    if (!wakenet_model) {
      ESP_LOGE(TAG, "❌ model 分区没有 WakeNet 唤醒词模型");
      DeinitWakeNetLocked();
      return ESP_ERR_NOT_FOUND;
    }

    for (int i = 0; i < wake_models->num; ++i) {
      ESP_LOGI(TAG, "📦 小智 SR 模型 %d: %s", i, wake_models->model_name[i]);
    }

    wake_words.clear();
    const char *words = esp_srmodel_get_wake_words(wake_models, wakenet_model);
    if (words) {
      std::stringstream ss(words);
      std::string word;
      while (std::getline(ss, word, ';')) {
        if (!word.empty()) {
          wake_words.push_back(word);
        }
      }
    }

    std::string input_format(kInputChannels, 'M');
    afe_config =
        afe_config_init(input_format.c_str(), wake_models, AFE_TYPE_SR,
                        AFE_MODE_HIGH_PERF);
    if (!afe_config) {
      ESP_LOGE(TAG, "❌ 小智 AFE 配置创建失败");
      DeinitWakeNetLocked();
      return ESP_FAIL;
    }
    afe_config->aec_init = false;
    afe_config->aec_mode = AEC_MODE_SR_HIGH_PERF;
    afe_config->afe_perferred_core = 1;
    afe_config->afe_perferred_priority = 1;
    afe_config->fixed_first_channel = true;
    afe_config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;

    afe_iface = esp_afe_handle_from_config(afe_config);
    if (!afe_iface) {
      ESP_LOGE(TAG, "❌ 小智 AFE 句柄获取失败");
      DeinitWakeNetLocked();
      return ESP_FAIL;
    }
    afe_data = afe_iface->create_from_config(afe_config);
    if (!afe_data) {
      ESP_LOGE(TAG, "❌ 小智 AFE 唤醒实例创建失败");
      DeinitWakeNetLocked();
      return ESP_ERR_NO_MEM;
    }
    if (afe_iface->print_pipeline) {
      afe_iface->print_pipeline(afe_data);
    }

    ESP_LOGI(TAG, "✅ 小智 AFE 唤醒已就绪 model=%s input=%s sr=%d feed=%d fetch=%d ch=%d word=%s",
             wakenet_model, input_format.c_str(),
             afe_iface->get_samp_rate(afe_data),
             afe_iface->get_feed_chunksize(afe_data),
             afe_iface->get_fetch_chunksize(afe_data),
             afe_iface->get_channel_num(afe_data),
             wake_words.empty() ? "未知" : wake_words.front().c_str());
    ESP_LOGI(TAG, "📊 小智 AFE 初始化任务栈余量=%u",
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    return ESP_OK;
  }

  void CaptureTask() {
    ESP_LOGI(TAG, "📊 小智录音任务启动栈余量=%u",
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    int frame_count = 0;
    int sent_count = 0;
    std::vector<int16_t> pcm;
    encode_buffer.resize(encoder_out_bytes);
    while (IsCaptureRunning()) {
      if (!ReadMonoFrame(pcm)) {
        vTaskDelay(pdMS_TO_TICKS(20));
        continue;
      }

      if ((int)encode_buffer.size() < encoder_out_bytes) {
        encode_buffer.resize(encoder_out_bytes);
      }
      esp_audio_enc_in_frame_t in = {
          .buffer = (uint8_t *)pcm.data(),
          .len = (uint32_t)(pcm.size() * sizeof(int16_t)),
      };
      esp_audio_enc_out_frame_t out = {
          .buffer = encode_buffer.data(),
          .len = (uint32_t)encode_buffer.size(),
          .encoded_bytes = 0,
          .pts = 0,
      };
      esp_audio_err_t ret = esp_opus_enc_process(opus_encoder, &in, &out);
      if (ret != ESP_AUDIO_ERR_OK || out.encoded_bytes == 0) {
        ESP_LOGW(TAG, "⚠️ 小智 Opus 编码失败 ret=%d", ret);
        continue;
      }
      ++frame_count;

      MqttProtocol *target = nullptr;
      {
        std::lock_guard<std::mutex> lock(mutex);
        target = protocol;
      }
      if (!target) {
        break;
      }

      auto packet = std::make_unique<AudioPacket>();
      packet->sample_rate = kEncodeSampleRate;
      packet->frame_duration = kFrameDurationMs;
      packet->timestamp = (uint32_t)(esp_timer_get_time() / 1000ULL);
      packet->payload.assign(encode_buffer.begin(),
                             encode_buffer.begin() + out.encoded_bytes);
      esp_err_t send_ret = target->SendAudio(std::move(packet));
      if (send_ret != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 小智音频帧发送失败: %s", esp_err_to_name(send_ret));
        vTaskDelay(pdMS_TO_TICKS(20));
      } else {
        ++sent_count;
        if (sent_count % 50 == 0) {
          ESP_LOGI(TAG,
                   "📊 小智录音发送统计 frames=%d sent=%d mic=%d avg=%d peak=%d opus=%u",
                   frame_count, sent_count, last_capture_channel,
                   last_capture_avg, last_capture_peak,
                   (unsigned)out.encoded_bytes);
        }
      }
    }

    {
      std::lock_guard<std::mutex> lock(mutex);
      capture_task = nullptr;
      capture_running = false;
    }
    ESP_LOGI(TAG, "🧹 小智录音任务已退出");
  }

  void WakeDetectionTask() {
    ESP_LOGI(TAG, "📊 小智语音唤醒监听栈余量=%u",
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    int feed_size = 0;
    int fetch_size = 0;
    int feed_channels = kInputChannels;
    int fetch_channels = 1;
    if (afe_iface && afe_data) {
      feed_size = afe_iface->get_feed_chunksize(afe_data);
      fetch_size = afe_iface->get_fetch_chunksize(afe_data);
      feed_channels = afe_iface->get_feed_channel_num
                          ? afe_iface->get_feed_channel_num(afe_data)
                          : afe_iface->get_channel_num(afe_data);
      fetch_channels = afe_iface->get_fetch_channel_num
                           ? afe_iface->get_fetch_channel_num(afe_data)
                           : 1;
    }
    if (feed_size <= 0 || feed_channels <= 0) {
      ESP_LOGE(TAG, "❌ 小智 AFE 唤醒 feed 参数无效 size=%d ch=%d",
               feed_size, feed_channels);
      std::lock_guard<std::mutex> lock(mutex);
      wake_task = nullptr;
      wake_running = false;
      return;
    }

    ESP_LOGI(TAG, "🎤 小智 AFE 唤醒监听参数 feed=%d/%dch fetch=%d/%dch wait=%dms",
             feed_size, feed_channels, fetch_size, fetch_channels,
             kWakeFetchTimeoutMs);
    int energy_frame_count = 0;
    std::vector<int16_t> pcm;
    while (IsWakeDetectionRunning()) {
      if (!ReadWakeWordFrame(pcm, feed_size, feed_channels)) {
        vTaskDelay(pdMS_TO_TICKS(20));
        continue;
      }

      ++energy_frame_count;
      if (energy_frame_count % 100 == 0) {
        int peak = 0;
        int64_t sum_abs = 0;
        for (int16_t sample : pcm) {
          int value = std::abs((int)sample);
          peak = std::max(peak, value);
          sum_abs += value;
        }
        int avg = pcm.empty() ? 0 : (int)(sum_abs / (int64_t)pcm.size());
        ESP_LOGI(TAG,
                 "📊 唤醒电平 [输入选择=%d] ch0 avg=%d peak=%d | ch1 avg=%d peak=%d "
                 "| AFE avg=%d peak=%d",
                 s_probe_sel, last_wake_avg, last_wake_peak,
                 s_other_ch_avg, s_other_ch_peak, avg, peak);
        // 每次打点后切下一种输入选择：1=差分(驱动默认) 5=单端MIC1P 6=单端MIC2P
#if XZ_PROBE_MIC_INPUT
        s_probe_sel = codec->ProbeMicInputNext();
#endif
      }

      int feed_ret = afe_iface->feed(afe_data, pcm.data());
      if (feed_ret < 0) {
        ESP_LOGW(TAG, "⚠️ 小智 AFE 喂入失败 ret=%d", feed_ret);
        vTaskDelay(pdMS_TO_TICKS(10));
        continue;
      }

      afe_fetch_result_t *result =
          afe_iface->fetch_with_delay(afe_data, pdMS_TO_TICKS(kWakeFetchTimeoutMs));
      if (!result || result->ret_value == ESP_FAIL) {
        continue;
      }

      if (result->wakeup_state == WAKENET_DETECTED) {
        std::function<void(const std::string &)> callback;
        std::string wake_word;
        int wake_index = result->wakenet_model_index - 1;
        if (wake_index >= 0 && wake_index < (int)wake_words.size()) {
          wake_word = wake_words[wake_index];
        }
        if (wake_word.empty()) {
          wake_word = "你好小智";
        }
        {
          std::lock_guard<std::mutex> lock(mutex);
          wake_running = false;
          wake_task = nullptr;
          callback = wake_callback;
        }
        ESP_LOGI(TAG, "🎤 小智唤醒词触发: %s channel=%d volume=%.1f",
                 wake_word.c_str(), result->trigger_channel_id,
                 result->data_volume);
        if (callback) {
          callback(wake_word);
        }
        return;
      }
    }

    {
      std::lock_guard<std::mutex> lock(mutex);
      wake_task = nullptr;
      wake_running = false;
    }
    ESP_LOGI(TAG, "🧹 小智语音唤醒监听已退出");
  }

  void OutputTask() {
    while (true) {
      AudioPacket *raw = nullptr;
      if (xQueueReceive(playback_queue, &raw, portMAX_DELAY) != pdTRUE) {
        continue;
      }
      if (!raw) {
        break;
      }
      std::unique_ptr<AudioPacket> packet(raw);
      uint32_t abort_epoch = 0;
      {
        std::lock_guard<std::mutex> lock(mutex);
        abort_epoch = playback_abort_epoch;
      }
      DecodeAndPlay(*packet, abort_epoch);
    }

    {
      std::lock_guard<std::mutex> lock(mutex);
      if (codec) {
        codec->EnableOutput(false);
      }
      output_task = nullptr;
    }
    ESP_LOGI(TAG, "🧹 小智播放任务已退出");
  }

  void DecodeAndPlay(const AudioPacket &packet, uint32_t abort_epoch) {
    if (packet.sample_rate <= 0 || packet.frame_duration <= 0 ||
        packet.payload.empty()) {
      return;
    }
    if (PlaybackAborted(abort_epoch)) {
      return;
    }
    if (packet.sample_rate != decoder_sample_rate ||
        packet.frame_duration != decoder_frame_duration) {
      if (OpenDecoder(packet.sample_rate, packet.frame_duration) != ESP_OK) {
        return;
      }
    }
    if (PlaybackAborted(abort_epoch)) {
      return;
    }

    std::vector<int16_t> pcm(decoder_frame_samples);
    esp_audio_dec_in_raw_t raw = {
        .buffer = (uint8_t *)packet.payload.data(),
        .len = (uint32_t)packet.payload.size(),
        .consumed = 0,
        .frame_recover = ESP_AUDIO_DEC_RECOVERY_NONE,
    };
    esp_audio_dec_out_frame_t out = {
        .buffer = (uint8_t *)pcm.data(),
        .len = (uint32_t)(pcm.size() * sizeof(int16_t)),
        .needed_size = 0,
        .decoded_size = 0,
    };
    esp_audio_dec_info_t info = {};
    esp_audio_err_t ret = esp_opus_dec_decode(opus_decoder, &raw, &out, &info);
    if (ret != ESP_AUDIO_ERR_OK || out.decoded_size == 0) {
      ESP_LOGW(TAG, "⚠️ 小智 Opus 解码失败 ret=%d", ret);
      return;
    }
    pcm.resize(out.decoded_size / sizeof(int16_t));
    if (PlaybackAborted(abort_epoch)) {
      return;
    }

    if (packet.sample_rate != kOutputSampleRate && output_resampler) {
      uint32_t out_samples = 0;
      if (esp_ae_rate_cvt_get_max_out_sample_num(output_resampler, pcm.size(),
                                                 &out_samples) ==
              ESP_AE_ERR_OK &&
          out_samples > 0) {
        std::vector<int16_t> resampled(out_samples);
        uint32_t actual = out_samples;
        esp_ae_err_t cvt_ret = esp_ae_rate_cvt_process(
            output_resampler, (esp_ae_sample_t)pcm.data(), pcm.size(),
            (esp_ae_sample_t)resampled.data(), &actual);
        if (cvt_ret == ESP_AE_ERR_OK && actual > 0) {
          resampled.resize(actual);
          pcm = std::move(resampled);
        }
      }
    }

    if (PlaybackAborted(abort_epoch)) {
      return;
    }
    if (codec && codec->EnableOutput(true) == ESP_OK) {
      codec->Write(pcm);
    }
  }

  bool IsCaptureRunning() {
    std::lock_guard<std::mutex> lock(mutex);
    return capture_running && !stopping;
  }

  bool IsWakeDetectionRunning() {
    std::lock_guard<std::mutex> lock(mutex);
    return wake_running && !capture_running && !stopping;
  }

  void CleanupLocked() {
    if (playback_queue) {
      AudioPacket *raw = nullptr;
      while (xQueueReceive(playback_queue, &raw, 0) == pdTRUE) {
        delete raw;
      }
      vQueueDelete(playback_queue);
      playback_queue = nullptr;
    }
    if (opus_encoder) {
      esp_opus_enc_close(opus_encoder);
      opus_encoder = nullptr;
    }
    if (opus_decoder) {
      esp_opus_dec_close(opus_decoder);
      opus_decoder = nullptr;
    }
    if (input_resampler) {
      esp_ae_rate_cvt_close(input_resampler);
      input_resampler = nullptr;
    }
    if (output_resampler) {
      esp_ae_rate_cvt_close(output_resampler);
      output_resampler = nullptr;
    }
    DeinitWakeNetLocked();
    if (codec) {
      codec->Deinit();
      codec.reset();
    }
  }

  void DeinitWakeNetLocked() {
    if (afe_iface && afe_data) {
      afe_iface->destroy(afe_data);
    }
    afe_data = nullptr;
    afe_iface = nullptr;
    if (afe_config) {
      afe_config_free(afe_config);
      afe_config = nullptr;
    }
    if (wake_models) {
      esp_srmodel_deinit(wake_models);
      wake_models = nullptr;
    }
    wake_words.clear();
  }

  static void WaitTaskExit(TaskHandle_t *handle, int timeout_ms) {
    if (!handle || !*handle) {
      return;
    }
    int waited = 0;
    while (*handle && waited < timeout_ms) {
      vTaskDelay(pdMS_TO_TICKS(20));
      waited += 20;
    }
    if (*handle) {
      ESP_LOGW(TAG, "⚠️ 小智音频任务退出等待超时");
    }
  }

  static void CaptureTaskEntry(void *arg) {
    static_cast<Impl *>(arg)->CaptureTask();
    app_page_runtime_untrack_current_task();
    vTaskDeleteWithCaps(nullptr);
  }

  static void WakeTaskEntry(void *arg) {
    static_cast<Impl *>(arg)->WakeDetectionTask();
    app_page_runtime_untrack_current_task();
    vTaskDeleteWithCaps(nullptr);
  }

  static void WakeNetInitTaskEntry(void *arg) {
    WakeNetInitContext *ctx = static_cast<WakeNetInitContext *>(arg);
    if (ctx && ctx->self) {
      ctx->result = ctx->self->EnsureWakeNetInWorkerTask();
    }
    if (ctx && ctx->done) {
      xSemaphoreGive(ctx->done);
    }
    app_page_runtime_untrack_current_task();
    vTaskDeleteWithCaps(nullptr);
  }

  static void OutputTaskEntry(void *arg) {
    static_cast<Impl *>(arg)->OutputTask();
    app_page_runtime_untrack_current_task();
    vTaskDeleteWithCaps(nullptr);
  }
};

AudioEngine::AudioEngine() : impl_(new Impl()) {}

AudioEngine::~AudioEngine() { Stop(); }

esp_err_t AudioEngine::SetOutputVolume(int volume) {
  if (volume < 0 || volume > 100) return ESP_ERR_INVALID_ARG;
  return impl_->codec ? impl_->codec->SetOutputVolume(volume) : ESP_ERR_INVALID_STATE;
}

esp_err_t AudioEngine::Start(MqttProtocol *protocol) {
  return impl_->Start(protocol);
}

void AudioEngine::Stop() { impl_->Stop(); }

esp_err_t AudioEngine::StartCapture() { return impl_->StartCapture(); }

void AudioEngine::StopCapture() { impl_->StopCapture(); }

void AudioEngine::AbortPlayback() { impl_->AbortPlayback(); }

esp_err_t AudioEngine::StartWakeDetection(
    std::function<void(const std::string &)> callback) {
  return impl_->StartWakeDetection(callback);
}

void AudioEngine::StopWakeDetection() { impl_->StopWakeDetection(); }

void AudioEngine::PushIncomingAudio(std::unique_ptr<AudioPacket> packet) {
  impl_->PushIncomingAudio(std::move(packet));
}

bool AudioEngine::IsStarted() const { return impl_->IsStarted(); }

}  // namespace xiaozhi
