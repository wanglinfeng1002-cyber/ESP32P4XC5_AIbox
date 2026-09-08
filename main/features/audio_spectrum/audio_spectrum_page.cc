// 🧭 源码使用 UTF-8 编码
#include "audio_spectrum_page.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

#include "app_assets.h"
#include "app_nav_button.h"
#include "app_page_runtime.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "dsps_fft2r.h"
#include "dsps_wind_hann.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {

static const char *TAG = "audio_spectrum";

// 与小智音频引擎保持一致：ES8389 无 MCLK，本板实测速率 16 kHz
static constexpr int kSampleRate = 16000;
static constexpr int kFftSize = 1024;
static constexpr int kBarCount = 48;
// ES8389 立体声：ch0=麦克风，ch1=DAC 回采参考（范例板是 ES7210 四麦阵列）
static constexpr int kI2sInputSlots = 2;
static constexpr int kI2sMicSlot = 0;
static constexpr float kMicGainDb = 26.0f;
static constexpr float kMinDisplayDb = -98.0f;
static constexpr float kBaseNoiseFloorDb = -88.0f;
static constexpr float kMinDynamicRangeDb = 28.0f;
static constexpr float kMaxDisplayDb = -20.0f;
static constexpr float kSilenceRmsDb = -45.0f;
static constexpr float kQuietGateRmsDb = -50.0f;
static constexpr float kActiveGateRmsDb = -34.0f;
static constexpr float kMinFreqHz = 45.0f;
static constexpr float kMaxFreqHz = 12000.0f;
static constexpr int kUiUpdatePeriodMs = 40;
static constexpr UBaseType_t kTaskPriority = 4;
static constexpr uint32_t kTaskStack = 20480;
static constexpr int kAudioResourceRetryCount = 12;
static constexpr int kAudioResourceRetryDelayMs = 80;
static constexpr int kCanvasW = 1280;
static constexpr int kCanvasH = 322;
static constexpr int kCanvasGap = 4;
static constexpr int kCanvasMinBarH = 3;
static constexpr uint16_t kI2sInputChannelMask =
    ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0) | ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1);

// 🔌 AIbox 板 ES8389：MCLK 未连线（见 xiaozhi_audio_engine.cc 的引脚说明）
static constexpr gpio_num_t kAudioMclk = GPIO_NUM_NC;
static constexpr gpio_num_t kAudioWs = GPIO_NUM_10;
static constexpr gpio_num_t kAudioBclk = GPIO_NUM_12;
static constexpr gpio_num_t kAudioDin = GPIO_NUM_11;
static constexpr gpio_num_t kCodecSda = GPIO_NUM_7;
static constexpr gpio_num_t kCodecScl = GPIO_NUM_8;

class SpectrumInput {
 public:
  esp_err_t Init() {
    if (input_open_) {
      ESP_LOGI(TAG, "✅ ES7210 麦克风频谱输入已初始化，跳过重复启动");
      return ESP_OK;
    }
    esp_err_t ret = InitI2c();
    if (ret != ESP_OK) {
      Deinit();
      return ret;
    }
    ret = InitI2s();
    if (ret != ESP_OK) {
      Deinit();
      return ret;
    }
    ret = InitCodec();
    if (ret != ESP_OK) {
      Deinit();
      return ret;
    }
    ret = OpenInput();
    if (ret != ESP_OK) {
      Deinit();
      return ret;
    }
    ESP_LOGI(TAG, "✅ ES7210 麦克风频谱输入初始化完成");
    return ESP_OK;
  }

  void Deinit() {
    if (input_open_ && input_dev_) {
      esp_codec_dev_close(input_dev_);
      input_open_ = false;
      rx_channel_enabled_ = false;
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
    if (data_if_) {
      audio_codec_delete_data_if(data_if_);
      data_if_ = nullptr;
    }
    if (tx_handle_) {
      if (tx_channel_enabled_) {
        i2s_channel_disable(tx_handle_);
        tx_channel_enabled_ = false;
      }
      i2s_del_channel(tx_handle_);
      tx_handle_ = nullptr;
    }
    if (rx_handle_) {
      if (rx_channel_enabled_) {
        i2s_channel_disable(rx_handle_);
        rx_channel_enabled_ = false;
      }
      i2s_del_channel(rx_handle_);
      rx_handle_ = nullptr;
    }
    if (i2c_bus_) {
      i2c_del_master_bus(i2c_bus_);
      i2c_bus_ = nullptr;
    }
    ESP_LOGI(TAG, "🧹 ES7210 麦克风频谱输入资源已释放");
  }

  bool Read(std::vector<int16_t> &samples) {
    if (!input_open_ || !input_dev_ || samples.empty()) {
      return false;
    }
    const int frame_samples = (int)samples.size();
    raw_samples_.resize((size_t)frame_samples * kI2sInputSlots);
    int ret = esp_codec_dev_read(input_dev_, raw_samples_.data(),
                                 raw_samples_.size() * sizeof(int16_t));
    if (ret != ESP_CODEC_DEV_OK) {
      ESP_LOGW(TAG, "⚠️ ES7210 麦克风读取失败 ret=%d", ret);
      return false;
    }

    // 固定取麦克风声道：ch1 是自己的播放回采，"取最响"会把喇叭输出画成频谱
    const int best_slot = kI2sMicSlot;
    int64_t abs_sum = 0;
    int best_peak = 0;
    for (int i = 0; i < frame_samples; ++i) {
      int value =
          std::abs((int)raw_samples_[(size_t)i * kI2sInputSlots + best_slot]);
      abs_sum += value;
      best_peak = std::max(best_peak, value);
    }
    const int best_avg = (int)(abs_sum / frame_samples);

    for (int i = 0; i < frame_samples; ++i) {
      samples[i] = raw_samples_[(size_t)i * kI2sInputSlots + best_slot];
    }
    last_mic_slot_ = best_slot;
    last_avg_ = std::max(best_avg, 0);
    last_peak_ = best_peak;
    return true;
  }

  int LastMicSlot() const { return last_mic_slot_; }
  int LastAvg() const { return last_avg_; }
  int LastPeak() const { return last_peak_; }

 private:
  i2c_master_bus_handle_t i2c_bus_ = nullptr;
  i2s_chan_handle_t tx_handle_ = nullptr;
  i2s_chan_handle_t rx_handle_ = nullptr;
  const audio_codec_data_if_t *data_if_ = nullptr;
  const audio_codec_ctrl_if_t *input_ctrl_if_ = nullptr;
  const audio_codec_if_t *input_codec_if_ = nullptr;
  esp_codec_dev_handle_t input_dev_ = nullptr;
  bool input_open_ = false;
  bool tx_channel_enabled_ = false;
  bool rx_channel_enabled_ = false;
  int last_mic_slot_ = 0;
  int last_avg_ = 0;
  int last_peak_ = 0;
  std::vector<int16_t> raw_samples_;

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
    esp_err_t ret = ESP_FAIL;
    for (int attempt = 0; attempt < kAudioResourceRetryCount; ++attempt) {
      ret = i2c_new_master_bus(&cfg, &i2c_bus_);
      if (ret == ESP_OK) {
        return ret;
      }
      if (ret == ESP_ERR_INVALID_STATE) {
        if (attempt == 0) {
          ESP_LOGW(TAG, "⚠️ 频谱 I2C 正在被其它音频页面占用，等待释放");
        }
        vTaskDelay(pdMS_TO_TICKS(kAudioResourceRetryDelayMs));
        continue;
      }
      break;
    }
    ESP_LOGE(TAG, "❌ 频谱 I2C 初始化失败: %s", esp_err_to_name(ret));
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
    esp_err_t ret = ESP_FAIL;
    for (int attempt = 0; attempt < kAudioResourceRetryCount; ++attempt) {
      ret = i2s_new_channel(&chan_cfg, nullptr, &rx_handle_);
      if (ret == ESP_OK) {
        break;
      }
      if (ret == ESP_ERR_NOT_FOUND || ret == ESP_ERR_INVALID_STATE) {
        if (attempt == 0) {
          ESP_LOGW(TAG, "⚠️ 频谱 I2S 正在被其它音频页面占用，等待释放");
        }
        vTaskDelay(pdMS_TO_TICKS(kAudioResourceRetryDelayMs));
        continue;
      }
      break;
    }
    if (ret != ESP_OK) {
      ESP_LOGE(TAG, "❌ 频谱 I2S 通道创建失败: %s", esp_err_to_name(ret));
      return ret;
    }

    // ES8389 是立体声 codec（ch0=麦克风，ch1=DAC 回采），不是范例板的 TDM 四麦阵列
    i2s_std_config_t std_cfg = {
        .clk_cfg =
            {
                .sample_rate_hz = kSampleRate,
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
                .dout = I2S_GPIO_UNUSED,
                .din = kAudioDin,
                .invert_flags =
                    {
                        .mclk_inv = false,
                        .bclk_inv = false,
                        .ws_inv = false,
                    },
            },
    };

    ret = i2s_channel_init_std_mode(rx_handle_, &std_cfg);
    if (ret == ESP_OK) {
      ret = i2s_channel_enable(rx_handle_);
      if (ret == ESP_OK) {
        rx_channel_enabled_ = true;
      }
    }
    if (ret != ESP_OK) {
      ESP_LOGE(TAG, "❌ 频谱 I2S 初始化失败: %s", esp_err_to_name(ret));
      return ret;
    }
    ESP_LOGI(TAG, "✅ 频谱 I2S 已按 RX-only STD 立体声时钟配置");
    return ESP_OK;
  }

  esp_err_t InitCodec() {
    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = I2S_NUM_0,
        .rx_handle = rx_handle_,
        .tx_handle = nullptr,
        .clk_src = I2S_CLK_SRC_DEFAULT,
    };
    data_if_ = audio_codec_new_i2s_data(&i2s_cfg);
    if (!data_if_) {
      ESP_LOGE(TAG, "❌ 频谱 I2S data_if 创建失败");
      return ESP_ERR_NO_MEM;
    }

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = I2C_NUM_1,
        .addr = ES8389_CODEC_DEFAULT_ADDR,
        .bus_handle = i2c_bus_,
    };
    input_ctrl_if_ = audio_codec_new_i2c_ctrl(&i2c_cfg);
    if (!input_ctrl_if_) {
      ESP_LOGE(TAG, "❌ ES8389 控制接口创建失败");
      return ESP_ERR_NO_MEM;
    }

    // 频谱页只采集，不出声：codec_mode 用 ADC，PA 不动
    es8389_codec_cfg_t es8389_cfg = {};
    es8389_cfg.ctrl_if = input_ctrl_if_;
    es8389_cfg.codec_mode = ESP_CODEC_DEV_WORK_MODE_ADC;
    es8389_cfg.pa_pin = GPIO_NUM_NC;
    es8389_cfg.master_mode = false;
    es8389_cfg.use_mclk = false;  // 本板 MCLK 未连线
    es8389_cfg.digital_mic = false;
    input_codec_if_ = es8389_codec_new(&es8389_cfg);
    if (!input_codec_if_) {
      ESP_LOGE(TAG, "❌ ES8389 codec 创建失败");
      return ESP_ERR_NO_MEM;
    }

    esp_codec_dev_cfg_t dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN,
        .codec_if = input_codec_if_,
        .data_if = data_if_,
    };
    input_dev_ = esp_codec_dev_new(&dev_cfg);
    if (!input_dev_) {
      ESP_LOGE(TAG, "❌ ES8389 输入设备创建失败");
      return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
  }

  esp_err_t OpenInput() {
    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .channel = kI2sInputSlots,
        .channel_mask = kI2sInputChannelMask,
        .sample_rate = kSampleRate,
        .mclk_multiple = 0,
    };
    int ret = esp_codec_dev_open(input_dev_, &fs);
    if (ret == ESP_CODEC_DEV_OK) {
      ret = esp_codec_dev_set_in_channel_gain(
          input_dev_, kI2sInputChannelMask, kMicGainDb);
    }
    if (ret != ESP_CODEC_DEV_OK) {
      ESP_LOGE(TAG, "❌ ES8389 麦克风开启失败 ret=%d", ret);
      return ESP_FAIL;
    }
    input_open_ = true;
    rx_channel_enabled_ = true;
    ESP_LOGI(TAG, "🎤 ES8389 麦克风已开启 sr=%dHz ch=%d mask=0x%x gain=%.1fdB",
             kSampleRate, kI2sInputSlots, (int)kI2sInputChannelMask,
             kMicGainDb);
    return ESP_OK;
  }
};

static SpectrumInput s_input;
static TaskHandle_t s_task = nullptr;
static bool s_running = false;
static bool s_fft_ready = false;
static std::mutex s_level_mutex;
static float s_levels[kBarCount];
static float s_peak_hold[kBarCount];
static float s_smoothed[kBarCount];
static float s_band_floor_db[kBarCount];
static float s_last_band_db[kBarCount];
static float s_peak_db = kMinDisplayDb;
static float s_rms_db = kMinDisplayDb;
static float s_activity_gate = 0.0f;
static float s_auto_floor_db = kBaseNoiseFloorDb;
static float s_auto_ceil_db = -50.0f;

static lv_obj_t *s_root = nullptr;
static lv_obj_t *s_status_label = nullptr;
static lv_obj_t *s_level_label = nullptr;
static lv_obj_t *s_bar_area = nullptr;
static lv_obj_t *s_bar_objs[kBarCount];
static lv_obj_t *s_peak_objs[kBarCount];
static lv_timer_t *s_ui_timer = nullptr;
static lv_timer_t *s_start_timer = nullptr;
static void (*s_back_cb)(void *user_ctx) = nullptr;
static void *s_back_user_ctx = nullptr;

static float *s_fft_data = nullptr;
static float *s_window = nullptr;

static void free_fft_buffers();

static void cleanup_spectrum_backend(void) {
  s_running = false;
  s_input.Deinit();
  if (s_fft_ready) {
    dsps_fft2r_deinit_fc32();
    s_fft_ready = false;
  }
  free_fft_buffers();
}

static float clamp01(float value) {
  if (value < 0.0f) return 0.0f;
  if (value > 1.0f) return 1.0f;
  return value;
}

static float clampf_range(float value, float min_value, float max_value) {
  if (value < min_value) return min_value;
  if (value > max_value) return max_value;
  return value;
}

static float db_to_level(float db, float floor_db, float ceil_db) {
  float range = std::max(ceil_db - floor_db, kMinDynamicRangeDb);
  float normalized = clamp01((db - floor_db) / range);
  return powf(normalized, 0.52f);
}

static float frequency_weight_db(int bar) {
  float t = (float)bar / (float)(kBarCount - 1);
  float presence_lift = 7.5f * t;
  float bass_trim = (t < 0.16f) ? (0.16f - t) * 10.0f : 0.0f;
  return presence_lift - bass_trim;
}

static lv_color_t bar_color_for_index(int index) {
  const float t = (float)index / (float)(kBarCount - 1);
  if (t < 0.34f) {
    return lv_color_mix(lv_color_hex(0x2DD4BF), lv_color_hex(0x22C55E),
                        (uint8_t)(255.0f * t / 0.34f));
  }
  if (t < 0.68f) {
    return lv_color_mix(lv_color_hex(0xFACC15), lv_color_hex(0x2DD4BF),
                        (uint8_t)(255.0f * (t - 0.34f) / 0.34f));
  }
  return lv_color_mix(lv_color_hex(0xF97316), lv_color_hex(0xFACC15),
                      (uint8_t)(255.0f * (t - 0.68f) / 0.32f));
}

static int canvas_bar_x(int index) {
  const int usable_w = kCanvasW - kCanvasGap * (kBarCount - 1);
  return (int)(((int64_t)index * usable_w) / kBarCount) +
         index * kCanvasGap;
}

static int canvas_bar_width(int index) {
  const int usable_w = kCanvasW - kCanvasGap * (kBarCount - 1);
  const int x0 = (int)(((int64_t)index * usable_w) / kBarCount);
  const int x1 = (int)(((int64_t)(index + 1) * usable_w) / kBarCount);
  return std::max(1, x1 - x0);
}

static int canvas_bar_height(float level) {
  return kCanvasMinBarH +
         (int)((float)(kCanvasH - kCanvasMinBarH) * clamp01(level));
}

static int canvas_peak_y(float peak) {
  int y = kCanvasH - kCanvasMinBarH -
          (int)((float)(kCanvasH - kCanvasMinBarH) * clamp01(peak));
  return std::max(0, std::min(kCanvasH - 2, y));
}


static void update_spectrum_bars(const float *levels, const float *peaks) {
  if (!s_bar_area) {
    return;
  }
  for (int i = 0; i < kBarCount; ++i) {
    lv_obj_t *bar = s_bar_objs[i];
    lv_obj_t *peak = s_peak_objs[i];
    if (!bar || !peak) {
      continue;
    }
    const float level = levels ? clamp01(levels[i]) : 0.0f;
    const float peak_level = peaks ? clamp01(peaks[i]) : 0.0f;
    const int x = canvas_bar_x(i);
    const int bar_w = canvas_bar_width(i);
    const int bar_h = canvas_bar_height(level);
    const int peak_y = canvas_peak_y(peak_level);
    const lv_color_t color = bar_color_for_index(i);

    lv_obj_set_pos(bar, x, kCanvasH - bar_h);
    lv_obj_set_size(bar, bar_w, bar_h);
    lv_obj_set_style_bg_color(bar, color, 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);

    lv_obj_set_pos(peak, x, peak_y);
    lv_obj_set_size(peak, bar_w, 2);
    lv_obj_set_style_bg_opa(peak, level > 0.04f ? LV_OPA_COVER : LV_OPA_40, 0);
  }
}

static void set_status_text(const char *text) {
  if (s_status_label && text) {
    lv_label_set_text(s_status_label, text);
  }
}

static esp_err_t allocate_fft_buffers() {
  if (s_fft_data && s_window) {
    return ESP_OK;
  }
  s_fft_data = static_cast<float *>(heap_caps_aligned_calloc(
      16, kFftSize * 2, sizeof(float), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  s_window = static_cast<float *>(heap_caps_aligned_calloc(
      16, kFftSize, sizeof(float), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  if (!s_fft_data || !s_window) {
    free_fft_buffers();
    ESP_LOGE(TAG, "❌ 频谱 FFT 缓冲区申请失败");
    return ESP_ERR_NO_MEM;
  }
  dsps_wind_hann_f32(s_window, kFftSize);
  return ESP_OK;
}

static void free_fft_buffers() {
  if (s_fft_data) {
    heap_caps_free(s_fft_data);
    s_fft_data = nullptr;
  }
  if (s_window) {
    heap_caps_free(s_window);
    s_window = nullptr;
  }
}

static void publish_levels(const float *levels, const float *peaks,
                           float peak_db, float rms_db) {
  std::lock_guard<std::mutex> lock(s_level_mutex);
  for (int i = 0; i < kBarCount; ++i) {
    s_levels[i] = levels[i];
    s_peak_hold[i] = peaks[i];
  }
  s_peak_db = peak_db;
  s_rms_db = rms_db;
}

static void analyze_samples(const std::vector<int16_t> &samples) {
  if (!s_fft_data || !s_window || samples.size() < kFftSize) {
    return;
  }

  int64_t sum = 0;
  int peak = 0;
  for (int i = 0; i < kFftSize; ++i) {
    int sample = samples[i];
    sum += sample;
    peak = std::max(peak, std::abs(sample));
  }
  const float dc = (float)sum / (float)kFftSize;
  float rms_acc = 0.0f;
  float prev_centered = 0.0f;
  float preemph_state = 0.0f;
  // 🎚️ 轻微预加重能让人声齿音、掌声和音乐高频不再被低频掩盖。
  for (int i = 0; i < kFftSize; ++i) {
    float centered = ((float)samples[i] - dc) / 32768.0f;
    rms_acc += centered * centered;
    float emphasized = centered - 0.82f * prev_centered;
    prev_centered = centered;
    preemph_state = preemph_state * 0.15f + emphasized * 0.85f;
    s_fft_data[i * 2] = preemph_state * s_window[i];
    s_fft_data[i * 2 + 1] = 0.0f;
  }
  const float rms = sqrtf(rms_acc / (float)kFftSize);
  const float peak_db = 20.0f * log10f((float)peak / 32768.0f + 1.0e-6f);
  const float rms_db = 20.0f * log10f(rms + 1.0e-6f);
  const bool quiet_frame = rms_db < kSilenceRmsDb;
  const float activity_gate = powf(clamp01((rms_db - kQuietGateRmsDb) /
                                           (kActiveGateRmsDb -
                                            kQuietGateRmsDb)),
                                  1.7f);
  s_activity_gate = activity_gate;

  dsps_fft2r_fc32(s_fft_data, kFftSize);
  dsps_bit_rev_fc32(s_fft_data, kFftSize);
  dsps_cplx2reC_fc32(s_fft_data, kFftSize);

  float levels[kBarCount] = {};
  float peaks[kBarCount] = {};
  float band_db[kBarCount] = {};
  float shaped_db[kBarCount] = {};
  float frame_band_peak_db = kMinDisplayDb;
  const float log_min = logf(kMinFreqHz);
  const float log_max = logf(kMaxFreqHz);
  for (int bar = 0; bar < kBarCount; ++bar) {
    float t0 = (float)bar / (float)kBarCount;
    float t1 = (float)(bar + 1) / (float)kBarCount;
    float low_hz = expf(log_min + (log_max - log_min) * t0);
    float high_hz = expf(log_min + (log_max - log_min) * t1);
    int bin0 = std::max(1, (int)floorf(low_hz * kFftSize / kSampleRate));
    int bin1 = std::min(kFftSize / 2 - 1,
                        std::max(bin0 + 1,
                                 (int)ceilf(high_hz * kFftSize / kSampleRate)));

    float power_sum = 0.0f;
    int power_count = 0;
    float max_bin_db = kMinDisplayDb;
    for (int bin = bin0; bin <= bin1; ++bin) {
      float re = s_fft_data[bin * 2];
      float im = s_fft_data[bin * 2 + 1];
      float power = re * re + im * im;
      power_sum += power;
      power_count++;
      // 📊 Hann 窗会吃掉约一半幅度，这里补偿后柱形更接近真实听感。
      float mag = sqrtf(power) * 4.0f / (float)kFftSize;
      max_bin_db = std::max(max_bin_db, 20.0f * log10f(mag + 1.0e-8f));
    }

    float mean_power = power_count > 0 ? power_sum / (float)power_count : 0.0f;
    float mean_mag = sqrtf(mean_power) * 4.0f / (float)kFftSize;
    float mean_db = 20.0f * log10f(mean_mag + 1.0e-8f);
    band_db[bar] = std::max(mean_db + 5.0f, max_bin_db - 2.0f);
  }

  // 🎛️ 频段间做一点点扩散，避免单个 FFT bin 跳动造成“断牙”。
  for (int bar = 0; bar < kBarCount; ++bar) {
    float total = band_db[bar] * 0.64f;
    float weight = 0.64f;
    if (bar > 0) {
      total += band_db[bar - 1] * 0.18f;
      weight += 0.18f;
    }
    if (bar + 1 < kBarCount) {
      total += band_db[bar + 1] * 0.18f;
      weight += 0.18f;
    }
    shaped_db[bar] = total / weight + frequency_weight_db(bar);
    frame_band_peak_db = std::max(frame_band_peak_db, shaped_db[bar]);
  }

  for (int bar = 0; bar < kBarCount; ++bar) {
    float floor_target = shaped_db[bar] - (quiet_frame ? 6.0f : 30.0f);
    floor_target = clampf_range(floor_target, kMinDisplayDb, -58.0f);
    float floor_alpha = quiet_frame ? 0.18f
                                    : (floor_target > s_band_floor_db[bar]
                                           ? 0.003f
                                           : 0.045f);
    s_band_floor_db[bar] +=
        (floor_target - s_band_floor_db[bar]) * floor_alpha;
  }

  float floor_target = quiet_frame
                           ? std::max(kMinDisplayDb, rms_db + 10.0f)
                           : std::min(kBaseNoiseFloorDb,
                                      frame_band_peak_db - 36.0f);
  float auto_floor_alpha =
      floor_target > s_auto_floor_db ? 0.18f : 0.045f;
  s_auto_floor_db += (floor_target - s_auto_floor_db) * auto_floor_alpha;

  float ceil_target = frame_band_peak_db + 4.0f;
  ceil_target = std::max(ceil_target, s_auto_floor_db + kMinDynamicRangeDb);
  ceil_target = clampf_range(ceil_target, -56.0f, kMaxDisplayDb);
  float ceil_alpha = ceil_target > s_auto_ceil_db ? 0.42f : 0.07f;
  s_auto_ceil_db += (ceil_target - s_auto_ceil_db) * ceil_alpha;

  for (int bar = 0; bar < kBarCount; ++bar) {
    float local_floor = std::max(s_auto_floor_db - 8.0f, s_band_floor_db[bar]);
    float local_ceil = std::max(s_auto_ceil_db, local_floor + kMinDynamicRangeDb);
    float over_noise = shaped_db[bar] - local_floor;
    float target = db_to_level(shaped_db[bar], local_floor, local_ceil);
    if (over_noise < 4.0f) {
      target *= clamp01(over_noise / 4.0f);
    }
    float transient = clamp01((shaped_db[bar] - s_last_band_db[bar]) / 14.0f);
    target = clamp01(target + transient * 0.11f);
    // 🔇 安静环境下底噪也会有 FFT 能量，按整帧 RMS 做门控避免无声时满屏高亮。
    target *= 0.03f + activity_gate * 0.97f;
    if (quiet_frame) {
      target *= 0.18f;
    }

    float attack = target > s_smoothed[bar] ? 0.86f : (quiet_frame ? 0.34f : 0.20f);
    s_smoothed[bar] = s_smoothed[bar] + (target - s_smoothed[bar]) * attack;
    levels[bar] = s_smoothed[bar];
    s_last_band_db[bar] += (shaped_db[bar] - s_last_band_db[bar]) * 0.38f;

    if (levels[bar] > s_peak_hold[bar]) {
      s_peak_hold[bar] = levels[bar];
    } else {
      s_peak_hold[bar] =
          std::max(0.0f, s_peak_hold[bar] - (quiet_frame ? 0.035f : 0.012f));
    }
    peaks[bar] = s_peak_hold[bar];
  }

  publish_levels(levels, peaks, peak_db, rms_db);
}

static void update_ui_timer_cb(lv_timer_t *timer) {
  LV_UNUSED(timer);
  float levels[kBarCount] = {};
  float peaks[kBarCount] = {};
  float peak_db = kMinDisplayDb;
  float rms_db = kMinDisplayDb;
  {
    std::lock_guard<std::mutex> lock(s_level_mutex);
    std::memcpy(levels, s_levels, sizeof(levels));
    std::memcpy(peaks, s_peak_hold, sizeof(peaks));
    peak_db = s_peak_db;
    rms_db = s_rms_db;
  }

  if (!s_root || !s_bar_area) {
    return;
  }

  update_spectrum_bars(levels, peaks);

  // 🧊 文本刷新成本高于柱形变化，降低频率避免占用 LVGL 帧时间
  static uint8_t label_skip = 0;
  if (s_level_label && (++label_skip >= 5)) {
    label_skip = 0;
    char text[96];
    snprintf(text, sizeof(text), "RMS %.0f dBFS   PEAK %.0f dBFS", rms_db,
             peak_db);
    lv_label_set_text(s_level_label, text);
  }
}

static void spectrum_task(app_page_task_context_t *task_ctx, void *arg) {
  LV_UNUSED(arg);
  ESP_LOGI(TAG, "🎤 频谱采集任务启动，栈余量=%u",
           (unsigned)uxTaskGetStackHighWaterMark(nullptr));

  std::vector<int16_t> samples(kFftSize);
  int64_t last_update_ms = 0;
  int64_t last_log_ms = 0;
  while (s_running && !app_page_runtime_task_should_stop(task_ctx)) {
    if (!s_input.Read(samples)) {
      vTaskDelay(pdMS_TO_TICKS(30));
      continue;
    }

    int64_t now_ms = esp_timer_get_time() / 1000;
    if (now_ms - last_update_ms < kUiUpdatePeriodMs) {
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }
    last_update_ms = now_ms;
    analyze_samples(samples);
    if (now_ms - last_log_ms >= 2000) {
      last_log_ms = now_ms;
      ESP_LOGI(TAG,
               "📊 频谱输入 mic=%d avg=%d peak=%d rms=%.0f gate=%.2f floor=%.0f ceil=%.0f",
               s_input.LastMicSlot(), s_input.LastAvg(), s_input.LastPeak(),
               s_rms_db, s_activity_gate, s_auto_floor_db, s_auto_ceil_db);
    }
  }

  s_task = nullptr;
  ESP_LOGI(TAG, "🧹 频谱采集任务已退出");
}

static esp_err_t start_spectrum() {
  if (s_task) {
    return ESP_OK;
  }

  std::fill(s_levels, s_levels + kBarCount, 0.0f);
  std::fill(s_peak_hold, s_peak_hold + kBarCount, 0.0f);
  std::fill(s_smoothed, s_smoothed + kBarCount, 0.0f);
  std::fill(s_band_floor_db, s_band_floor_db + kBarCount, kBaseNoiseFloorDb);
  std::fill(s_last_band_db, s_last_band_db + kBarCount, kMinDisplayDb);
  s_auto_floor_db = kBaseNoiseFloorDb;
  s_auto_ceil_db = -46.0f;
  set_status_text("麦克风启动中");

  esp_err_t ret = allocate_fft_buffers();
  if (ret != ESP_OK) {
    cleanup_spectrum_backend();
    return ret;
  }
  ret = dsps_fft2r_init_fc32(nullptr, CONFIG_DSP_MAX_FFT_SIZE);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "❌ ESP-DSP FFT 初始化失败: %s", esp_err_to_name(ret));
    cleanup_spectrum_backend();
    return ret;
  }
  s_fft_ready = true;

  ret = s_input.Init();
  if (ret != ESP_OK) {
    cleanup_spectrum_backend();
    return ret;
  }

  s_running = true;
  esp_err_t task_ret = app_page_runtime_start_task(
      APP_PAGE_AUDIO_SPECTRUM, "audio_spectrum", spectrum_task, nullptr,
      kTaskStack, kTaskPriority, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
      &s_task);
  if (task_ret != ESP_OK) {
    s_running = false;
    cleanup_spectrum_backend();
    ESP_LOGE(TAG, "❌ 频谱采集任务创建失败");
    return ESP_ERR_NO_MEM;
  }

  set_status_text("ES7210 实时采集中");
  ESP_LOGI(TAG, "✅ ES7210 实时频谱已启动");
  return ESP_OK;
}

static void stop_spectrum() {
  s_running = false;
  app_page_runtime_page_request_stop(APP_PAGE_AUDIO_SPECTRUM);
  int waited_ms = 0;
  while (s_task && waited_ms < 2000) {
    vTaskDelay(pdMS_TO_TICKS(20));
    waited_ms += 20;
  }
  if (s_task) {
    ESP_LOGW(TAG, "⚠️ 频谱采集任务退出等待超时");
  }

  cleanup_spectrum_backend();
  ESP_LOGI(TAG, "🧹 ES7210 实时频谱已停止");
}

static void start_spectrum_timer_cb(lv_timer_t *timer) {
  LV_UNUSED(timer);
  app_page_runtime_timer_delete(&s_start_timer);
  if (!s_root) {
    return;
  }
  esp_err_t ret = start_spectrum();
  if (ret != ESP_OK) {
    char text[96];
    snprintf(text, sizeof(text), "麦克风启动失败: %s", esp_err_to_name(ret));
    set_status_text(text);
    ESP_LOGE(TAG, "❌ %s", text);
  }
}

static lv_obj_t *create_label(lv_obj_t *parent, const char *text,
                              const lv_font_t *font, lv_color_t color) {
  lv_obj_t *label = lv_label_create(parent);
  lv_label_set_text(label, text);
  lv_obj_set_style_text_font(label, font, 0);
  lv_obj_set_style_text_color(label, color, 0);
  lv_obj_set_style_text_letter_space(label, 0, 0);
  return label;
}

static void back_clicked_cb(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
    return;
  }
  ESP_LOGI(TAG, "🏠 频谱页面请求返回主页: 主页按钮");
  if (s_back_cb) {
    s_back_cb(s_back_user_ctx);
  }
}

static void page_gesture_cb(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_GESTURE) {
    return;
  }
  lv_indev_t *indev = lv_indev_active();
  if (!indev) {
    return;
  }
  lv_dir_t dir = lv_indev_get_gesture_dir(indev);
  if (dir == LV_DIR_TOP || dir == LV_DIR_BOTTOM) {
    ESP_LOGI(TAG, "🏠 频谱页面手势返回主页");
    if (s_back_cb) {
      s_back_cb(s_back_user_ctx);
    }
    lv_indev_wait_release(indev);
    lv_event_stop_bubbling(e);
  }
}

static void build_header(lv_obj_t *root) {
  lv_obj_t *header = lv_obj_create(root);
  lv_obj_remove_style_all(header);
  lv_obj_set_size(header, LV_PCT(100), 52);
  lv_obj_set_style_bg_color(header, lv_color_hex(0x071017), 0);
  lv_obj_set_style_bg_grad_color(header, lv_color_hex(0x101B23), 0);
  lv_obj_set_style_bg_grad_dir(header, LV_GRAD_DIR_HOR, 0);
  lv_obj_set_style_bg_opa(header, LV_OPA_COVER, 0);
  lv_obj_set_style_pad_left(header, 30, 0);
  lv_obj_set_style_pad_right(header, 24, 0);
  lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN,
                        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

  s_status_label = create_label(header, "麦克风启动中", app_assets_font_ui_25(),
                                lv_color_hex(0x94A3B8));
  lv_obj_set_flex_grow(s_status_label, 1);
  lv_label_set_long_mode(s_status_label, LV_LABEL_LONG_DOT);

  app_nav_button_create_home(header, LV_ALIGN_DEFAULT, 0, 0, back_clicked_cb,
                             nullptr);
}

static void build_body(lv_obj_t *root) {
  lv_obj_t *body = lv_obj_create(root);
  lv_obj_remove_style_all(body);
  lv_obj_set_width(body, LV_PCT(100));
  lv_obj_set_flex_grow(body, 1);
  lv_obj_set_style_pad_left(body, 0, 0);
  lv_obj_set_style_pad_right(body, 0, 0);
  lv_obj_set_style_pad_top(body, 8, 0);
  lv_obj_set_style_pad_bottom(body, 18, 0);
  lv_obj_remove_flag(body, LV_OBJ_FLAG_SCROLLABLE);

  s_level_label = create_label(body, "RMS -- dBFS   PEAK -- dBFS",
                               app_assets_font_ui_25(),
                               lv_color_hex(0xD9F99D));
  lv_obj_set_pos(s_level_label, 34, 0);
  lv_obj_set_size(s_level_label, 520, 28);

  s_bar_area = lv_obj_create(body);
  lv_obj_remove_style_all(s_bar_area);
  lv_obj_set_pos(s_bar_area, 0, 34);
  lv_obj_set_size(s_bar_area, kCanvasW, kCanvasH);
  lv_obj_set_style_bg_color(s_bar_area, lv_color_hex(0x071119), 0);
  lv_obj_set_style_bg_grad_color(s_bar_area, lv_color_hex(0x0B151D), 0);
  lv_obj_set_style_bg_grad_dir(s_bar_area, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_bg_opa(s_bar_area, LV_OPA_COVER, 0);
  lv_obj_remove_flag(s_bar_area, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(s_bar_area, LV_OBJ_FLAG_CLICKABLE);

  for (int i = 1; i < 5; ++i) {
    lv_obj_t *grid = lv_obj_create(s_bar_area);
    lv_obj_remove_style_all(grid);
    lv_obj_set_pos(grid, 0, (kCanvasH * i) / 5);
    lv_obj_set_size(grid, kCanvasW, 1);
    lv_obj_set_style_bg_color(grid, lv_color_hex(0x162532), 0);
    lv_obj_set_style_bg_opa(grid, LV_OPA_60, 0);
  }

  for (int i = 0; i < kBarCount; ++i) {
    lv_obj_t *bar = lv_obj_create(s_bar_area);
    lv_obj_remove_style_all(bar);
    lv_obj_set_style_radius(bar, 2, 0);
    lv_obj_set_style_bg_color(bar, bar_color_for_index(i), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    s_bar_objs[i] = bar;

    lv_obj_t *peak = lv_obj_create(s_bar_area);
    lv_obj_remove_style_all(peak);
    lv_obj_set_style_bg_color(peak, lv_color_hex(0xE2E8F0), 0);
    lv_obj_set_style_bg_opa(peak, LV_OPA_40, 0);
    lv_obj_clear_flag(peak, LV_OBJ_FLAG_CLICKABLE);
    s_peak_objs[i] = peak;
  }
  update_spectrum_bars(nullptr, nullptr);
}

}

extern "C" void audio_spectrum_page_enter(lv_obj_t *parent) {
  if (s_root) {
    ESP_LOGW(TAG, "⚠️ 频谱页面已存在，跳过重复创建");
    return;
  }

  lv_obj_t *layer = lv_layer_top();
  s_root = lv_obj_create(layer ? layer : parent);
  lv_obj_remove_style_all(s_root);
  lv_obj_set_size(s_root, LV_PCT(100), LV_PCT(100));
  lv_obj_align(s_root, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(s_root, lv_color_hex(0x050B11), 0);
  lv_obj_set_style_bg_grad_color(s_root, lv_color_hex(0x0F172A), 0);
  lv_obj_set_style_bg_grad_dir(s_root, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
  lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(s_root, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(s_root, page_gesture_cb, LV_EVENT_GESTURE, nullptr);
  lv_obj_set_flex_flow(s_root, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(s_root, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);

  std::fill(s_bar_objs, s_bar_objs + kBarCount, nullptr);
  std::fill(s_peak_objs, s_peak_objs + kBarCount, nullptr);
  build_header(s_root);
  build_body(s_root);
  s_ui_timer = app_page_runtime_timer_create(APP_PAGE_AUDIO_SPECTRUM,
                                             update_ui_timer_cb,
                                             kUiUpdatePeriodMs, nullptr);
  s_start_timer = app_page_runtime_timer_create(APP_PAGE_AUDIO_SPECTRUM,
                                                start_spectrum_timer_cb, 650,
                                                nullptr);
  if (s_start_timer) {
    lv_timer_set_repeat_count(s_start_timer, 1);
  } else {
    ESP_LOGW(TAG, "⚠️ 频谱延迟启动 timer 创建失败，改为立即启动");
    start_spectrum_timer_cb(nullptr);
  }
  lv_obj_move_foreground(s_root);
  ESP_LOGI(TAG, "✅ LVGL 实时频谱页面已创建");
}

extern "C" void audio_spectrum_page_exit(void) {
  if (!s_root) {
    return;
  }

  ESP_LOGI(TAG, "🧹 销毁 LVGL 实时频谱页面");
  if (s_ui_timer) {
    app_page_runtime_timer_delete(&s_ui_timer);
  }
  if (s_start_timer) {
    app_page_runtime_timer_delete(&s_start_timer);
  }
  stop_spectrum();
  lv_obj_delete(s_root);
  s_root = nullptr;
  s_status_label = nullptr;
  s_level_label = nullptr;
  s_bar_area = nullptr;
  std::fill(s_bar_objs, s_bar_objs + kBarCount, nullptr);
  std::fill(s_peak_objs, s_peak_objs + kBarCount, nullptr);
}

extern "C" void audio_spectrum_page_set_back_cb(void (*cb)(void *user_ctx),
                                                void *user_ctx) {
  s_back_cb = cb;
  s_back_user_ctx = user_ctx;
}
