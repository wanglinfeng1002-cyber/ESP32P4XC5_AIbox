// -*- coding: utf-8 -*-
// ES8389 实时音乐频谱页面（复用 AudioService 16kHz 麦克风 PCM 旁路流 + ESP-DSP 1024 点 FFT）

#include "audio_spectrum_page.h"
#include "studio_style.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

#include "audio_service.h"
#include "dsps_fft2r.h"
#include "dsps_wind_hann.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

extern "C" {
#include "app_assets.h"
#include "app_nav_button.h"
#include "app_page_runtime.h"
#include "app_task_manager.h"
}

namespace {

constexpr const char *TAG = "audio_spectrum";

constexpr int kSampleRate = 16000;
constexpr int kFftSize = 1024;
constexpr int kRingSize = 2048;
constexpr int kBarCount = 48;
constexpr uint32_t kUiUpdatePeriodMs = 33;
constexpr uint32_t kTaskStack = 8192;
constexpr UBaseType_t kTaskPriority = 3;

constexpr float kMinFreqHz = 65.0f;
constexpr float kMaxFreqHz = 6200.0f;
constexpr float kMinDisplayDb = -105.0f;
constexpr float kMaxDisplayDb = -10.0f;
constexpr float kBaseNoiseFloorDb = -92.0f;
constexpr float kMinDynamicRangeDb = 24.0f;
constexpr float kSilenceRmsDb = -55.0f;
constexpr float kQuietGateRmsDb = -56.0f;
constexpr float kActiveGateRmsDb = -34.0f;

constexpr int kCanvasW = 1224;
constexpr int kCanvasH = 320;
constexpr int kCanvasGap = 4;
constexpr int kCanvasMinBarH = 4;

// ── ES8389 旁路环形缓冲（由 AudioInputTask 写入，spectrum_task 读取） ──
struct Es8389TapRing {
  portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
  int16_t buf[kRingSize] = {};
  uint32_t write_pos = 0;
  uint32_t total_written = 0;
  TaskHandle_t notify_task = nullptr;

  void Reset(TaskHandle_t task) {
    taskENTER_CRITICAL(&mux);
    memset(buf, 0, sizeof(buf));
    write_pos = 0;
    total_written = 0;
    notify_task = task;
    taskEXIT_CRITICAL(&mux);
  }

  void ClearNotifyTask() {
    taskENTER_CRITICAL(&mux);
    notify_task = nullptr;
    taskEXIT_CRITICAL(&mux);
  }

  void Push(const int16_t *data, size_t sample_count, int channels) {
    if (!data || sample_count == 0) return;
    const int step = channels > 1 ? channels : 1;
    TaskHandle_t to_notify = nullptr;

    taskENTER_CRITICAL(&mux);
    for (size_t i = 0; i < sample_count; i += (size_t)step) {
      buf[write_pos] = data[i];
      write_pos = (write_pos + 1) & (kRingSize - 1);
      total_written++;
    }
    to_notify = notify_task;
    taskEXIT_CRITICAL(&mux);

    if (to_notify != nullptr) {
      xTaskNotifyGive(to_notify);
    }
  }

  bool CopyLatest(int16_t *out, size_t count, uint32_t *out_seq) {
    if (!out || count > kRingSize) return false;
    taskENTER_CRITICAL(&mux);
    const uint32_t seq = total_written;
    if (seq < count) {
      taskEXIT_CRITICAL(&mux);
      return false;
    }
    uint32_t start = (write_pos + kRingSize - (uint32_t)count) & (kRingSize - 1);
    for (size_t i = 0; i < count; ++i) {
      out[i] = buf[(start + i) & (kRingSize - 1)];
    }
    taskEXIT_CRITICAL(&mux);
    if (out_seq) *out_seq = seq;
    return true;
  }
};

static Es8389TapRing s_ring;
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
static void (*s_back_cb)(void *user_ctx) = nullptr;
static void *s_back_user_ctx = nullptr;

static float *s_fft_data = nullptr;
static float *s_window = nullptr;

static void on_pcm_tap(const int16_t *data, size_t sample_count, int channels,
                       void *user_ctx) {
  (void)user_ctx;
  s_ring.Push(data, sample_count, channels);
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

static void cleanup_spectrum_backend(void) {
  s_running = false;
  AudioService::SetGlobalInputPcmTap(nullptr, nullptr);
  s_ring.ClearNotifyTask();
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
    return lv_color_mix(lv_color_hex(0xA1D276), lv_color_hex(0x77BD89),
                        (uint8_t)(255.0f * t / 0.34f));
  }
  if (t < 0.68f) {
    return lv_color_mix(lv_color_hex(0xF5CE6D), lv_color_hex(0xA1D276),
                        (uint8_t)(255.0f * (t - 0.34f) / 0.34f));
  }
  return lv_color_mix(lv_color_hex(0xEC8152), lv_color_hex(0xF5CE6D),
                      (uint8_t)(255.0f * (t - 0.68f) / 0.32f));
}

static int canvas_bar_x(int index) {
  const int usable_w = kCanvasW - kCanvasGap * (kBarCount - 1);
  return (int)(((int64_t)index * usable_w) / kBarCount) + index * kCanvasGap;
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
  if (!s_bar_area) return;
  for (int i = 0; i < kBarCount; ++i) {
    lv_obj_t *bar = s_bar_objs[i];
    lv_obj_t *peak = s_peak_objs[i];
    if (!bar || !peak) continue;
    const float level = levels ? clamp01(levels[i]) : 0.0f;
    const float peak_level = peaks ? clamp01(peaks[i]) : 0.0f;
    const int x = canvas_bar_x(i);
    const int bar_w = canvas_bar_width(i);
    const int bar_h = canvas_bar_height(level);
    const int peak_y = canvas_peak_y(peak_level);

    lv_obj_set_pos(bar, x, kCanvasH - bar_h);
    lv_obj_set_size(bar, bar_w, bar_h);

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
  if (s_fft_data && s_window) return ESP_OK;
  s_fft_data = static_cast<float *>(heap_caps_aligned_calloc(
      16, kFftSize * 2, sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  s_window = static_cast<float *>(heap_caps_aligned_calloc(
      16, kFftSize, sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!s_fft_data || !s_window) {
    free_fft_buffers();
    ESP_LOGE(TAG, "❌ 频谱 FFT 缓冲区申请失败");
    return ESP_ERR_NO_MEM;
  }
  dsps_wind_hann_f32(s_window, kFftSize);
  return ESP_OK;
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

static void analyze_samples(const int16_t *samples) {
  if (!s_fft_data || !s_window || !samples) return;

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
  const float activity_gate = powf(
      clamp01((rms_db - kQuietGateRmsDb) / (kActiveGateRmsDb - kQuietGateRmsDb)),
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
    int bin1 = std::min(
        kFftSize / 2 - 1,
        std::max(bin0 + 1, (int)ceilf(high_hz * kFftSize / kSampleRate)));

    float power_sum = 0.0f;
    int power_count = 0;
    float max_bin_db = kMinDisplayDb;
    for (int bin = bin0; bin <= bin1; ++bin) {
      float re = s_fft_data[bin * 2];
      float im = s_fft_data[bin * 2 + 1];
      float power = re * re + im * im;
      power_sum += power;
      power_count++;
      float mag = sqrtf(power) * 4.0f / (float)kFftSize;
      max_bin_db = std::max(max_bin_db, 20.0f * log10f(mag + 1.0e-8f));
    }

    float mean_power = power_count > 0 ? power_sum / (float)power_count : 0.0f;
    float mean_mag = sqrtf(mean_power) * 4.0f / (float)kFftSize;
    float mean_db = 20.0f * log10f(mean_mag + 1.0e-8f);
    band_db[bar] = std::max(mean_db + 5.0f, max_bin_db - 2.0f);
  }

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
    float floor_alpha =
        quiet_frame ? 0.18f
                    : (floor_target > s_band_floor_db[bar] ? 0.003f : 0.045f);
    s_band_floor_db[bar] += (floor_target - s_band_floor_db[bar]) * floor_alpha;
  }

  float floor_target =
      quiet_frame ? std::max(kMinDisplayDb, rms_db + 10.0f)
                  : std::min(kBaseNoiseFloorDb, frame_band_peak_db - 36.0f);
  float auto_floor_alpha = floor_target > s_auto_floor_db ? 0.18f : 0.045f;
  s_auto_floor_db += (floor_target - s_auto_floor_db) * auto_floor_alpha;

  float ceil_target = frame_band_peak_db + 4.0f;
  ceil_target = std::max(ceil_target, s_auto_floor_db + kMinDynamicRangeDb);
  ceil_target = clampf_range(ceil_target, -56.0f, kMaxDisplayDb);
  float ceil_alpha = ceil_target > s_auto_ceil_db ? 0.42f : 0.07f;
  s_auto_ceil_db += (ceil_target - s_auto_ceil_db) * ceil_alpha;

  for (int bar = 0; bar < kBarCount; ++bar) {
    float local_floor = std::max(s_auto_floor_db - 8.0f, s_band_floor_db[bar]);
    float local_ceil =
        std::max(s_auto_ceil_db, local_floor + kMinDynamicRangeDb);
    float over_noise = shaped_db[bar] - local_floor;
    float target = db_to_level(shaped_db[bar], local_floor, local_ceil);
    if (over_noise < 4.0f) {
      target *= clamp01(over_noise / 4.0f);
    }
    float transient = clamp01((shaped_db[bar] - s_last_band_db[bar]) / 14.0f);
    target = clamp01(target + transient * 0.11f);
    target *= 0.03f + activity_gate * 0.97f;
    if (quiet_frame) {
      target *= 0.18f;
    }

    float attack =
        target > s_smoothed[bar] ? 0.86f : (quiet_frame ? 0.34f : 0.20f);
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
  if (!s_root || !s_bar_area) return;

  update_spectrum_bars(levels, peaks);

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
  std::vector<int16_t> samples(kFftSize);
  uint32_t last_seq = 0;
  int64_t last_update_ms = 0;
  int64_t last_log_ms = 0;
  uint32_t fft_frames = 0;

  while (s_running && !app_page_runtime_task_should_stop(task_ctx)) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
    if (!s_running || app_page_runtime_task_should_stop(task_ctx)) break;

    uint32_t seq = 0;
    if (!s_ring.CopyLatest(samples.data(), kFftSize, &seq)) {
      continue;
    }
    if (seq - last_seq < 320) {
      continue;
    }
    int64_t now_ms = esp_timer_get_time() / 1000;
    if (now_ms - last_update_ms < (int64_t)kUiUpdatePeriodMs) {
      continue;
    }
    last_seq = seq;
    last_update_ms = now_ms;
    analyze_samples(samples.data());
    fft_frames++;
    if (now_ms - last_log_ms >= 1500) {
      last_log_ms = now_ms;
      ESP_LOGI(TAG,
               "📊 ES8389 频谱运行: fft_frames=%" PRIu32 " seq=%" PRIu32
               " rms=%.1fdBFS peak=%.1fdBFS gate=%.2f",
               fft_frames, seq, s_rms_db, s_peak_db, s_activity_gate);
    }
  }

  s_task = nullptr;
}

static esp_err_t start_spectrum() {
  if (s_task) return ESP_OK;

  std::fill(s_levels, s_levels + kBarCount, 0.0f);
  std::fill(s_peak_hold, s_peak_hold + kBarCount, 0.0f);
  std::fill(s_smoothed, s_smoothed + kBarCount, 0.0f);
  std::fill(s_band_floor_db, s_band_floor_db + kBarCount, kBaseNoiseFloorDb);
  std::fill(s_last_band_db, s_last_band_db + kBarCount, kMinDisplayDb);
  s_auto_floor_db = kBaseNoiseFloorDb;
  s_auto_ceil_db = -46.0f;

  esp_err_t ret = allocate_fft_buffers();
  if (ret != ESP_OK) {
    cleanup_spectrum_backend();
    return ret;
  }
  ret = dsps_fft2r_init_fc32(nullptr, kFftSize);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "❌ ESP-DSP FFT 初始化失败: %s", esp_err_to_name(ret));
    cleanup_spectrum_backend();
    return ret;
  }
  s_fft_ready = true;

  s_running = true;
  esp_err_t task_ret = app_page_runtime_start_task(
      APP_PAGE_AUDIO_SPECTRUM, "audio_spectrum", spectrum_task, nullptr,
      kTaskStack, kTaskPriority, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, &s_task);
  if (task_ret != ESP_OK) {
    s_running = false;
    cleanup_spectrum_backend();
    return ESP_ERR_NO_MEM;
  }

  s_ring.Reset(s_task);
  AudioService::SetGlobalInputPcmTap(on_pcm_tap, nullptr);
  set_status_text("ES8389 实时频谱采集中");
  ESP_LOGI(TAG, "✅ ES8389 实时音乐频谱已启动");
  return ESP_OK;
}

static void stop_spectrum() {
  s_running = false;
  AudioService::SetGlobalInputPcmTap(nullptr, nullptr);
  app_page_runtime_page_request_stop(APP_PAGE_AUDIO_SPECTRUM);
  if (s_task) {
    xTaskNotifyGive(s_task);
  }
  int waited_ms = 0;
  while (s_task && waited_ms < 1000) {
    vTaskDelay(pdMS_TO_TICKS(15));
    waited_ms += 15;
  }
  if (s_task) {
    ESP_LOGW(TAG, "⚠️ 频谱采集任务退出等待超时");
  }
  cleanup_spectrum_backend();
  ESP_LOGI(TAG, "✅ ES8389 实时音乐频谱已停止");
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
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (s_back_cb) s_back_cb(s_back_user_ctx);
}

static void page_gesture_cb(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_GESTURE) return;
  lv_indev_t *indev = lv_indev_active();
  if (!indev) return;
  lv_dir_t dir = lv_indev_get_gesture_dir(indev);
  if (dir == LV_DIR_TOP || dir == LV_DIR_BOTTOM) {
    if (s_back_cb) s_back_cb(s_back_user_ctx);
    lv_indev_wait_release(indev);
    lv_event_stop_bubbling(e);
  }
}

static void build_header(lv_obj_t *root) {
  lv_obj_t *header = lv_obj_create(root);
  lv_obj_remove_style_all(header);
  lv_obj_set_size(header, LV_PCT(100), 52);
  lv_obj_set_style_bg_color(header, lv_color_hex(0xEAD6BA), 0);
  lv_obj_set_style_bg_grad_color(header, lv_color_hex(0xDCC1A0), 0);
  lv_obj_set_style_bg_grad_dir(header, LV_GRAD_DIR_HOR, 0);
  lv_obj_set_style_bg_opa(header, LV_OPA_80, 0);
  studio_add_ivory_panel(header);
  lv_obj_set_style_pad_left(header, 30, 0);
  lv_obj_set_style_pad_right(header, 24, 0);
  lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN,
                        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

  s_status_label = create_label(header, "麦克风启动中", app_assets_font_ui_25(),
                                lv_color_hex(0x4C3728));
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
  lv_obj_set_style_pad_top(body, 8, 0);
  lv_obj_set_style_pad_bottom(body, 18, 0);
  lv_obj_remove_flag(body, LV_OBJ_FLAG_SCROLLABLE);

  s_level_label = create_label(body, "RMS -- dBFS   PEAK -- dBFS",
                               app_assets_font_ui_25(),
                               lv_color_hex(0x4C3728));
  lv_obj_set_pos(s_level_label, 34, 0);
  lv_obj_set_size(s_level_label, 520, 28);

  lv_obj_t *frame = lv_obj_create(body);
  lv_obj_remove_style_all(frame);
  lv_obj_remove_flag(frame, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(frame, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_pos(frame, 16, 32);
  lv_obj_set_size(frame, kCanvasW + 24, kCanvasH + 18);
  studio_add_wood_key(frame, STUDIO_KEY_WALNUT);

  s_bar_area = lv_obj_create(body);
  lv_obj_remove_style_all(s_bar_area);
  lv_obj_set_pos(s_bar_area, 28, 40);
  lv_obj_set_style_radius(s_bar_area, 12, 0);
  lv_obj_set_style_clip_corner(s_bar_area, true, 0);
  lv_obj_set_size(s_bar_area, kCanvasW, kCanvasH);
  lv_obj_set_style_bg_color(s_bar_area, lv_color_hex(0x372C23), 0);
  lv_obj_set_style_bg_grad_color(s_bar_area, lv_color_hex(0x201D18), 0);
  lv_obj_set_style_bg_grad_dir(s_bar_area, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_bg_opa(s_bar_area, LV_OPA_COVER, 0);
  lv_obj_set_style_outline_width(s_bar_area, 4, 0);
  lv_obj_set_style_outline_color(s_bar_area, lv_color_hex(STUDIO_WALNUT), 0);
  lv_obj_remove_flag(s_bar_area, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(s_bar_area, LV_OBJ_FLAG_CLICKABLE);

  for (int i = 1; i < 5; ++i) {
    lv_obj_t *grid = lv_obj_create(s_bar_area);
    lv_obj_remove_style_all(grid);
    lv_obj_set_pos(grid, 0, (kCanvasH * i) / 5);
    lv_obj_set_size(grid, kCanvasW, 1);
    lv_obj_set_style_bg_color(grid, lv_color_hex(0x4B3B2D), 0);
    lv_obj_set_style_bg_opa(grid, LV_OPA_60, 0);
  }

  for (int i = 0; i < kBarCount; ++i) {
    lv_obj_t *bar = lv_obj_create(s_bar_area);
    lv_obj_remove_style_all(bar);
    lv_obj_set_style_radius(bar, 2, 0);
    lv_obj_set_style_bg_color(bar, bar_color_for_index(i), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    s_bar_objs[i] = bar;

    lv_obj_t *peak = lv_obj_create(s_bar_area);
    lv_obj_remove_style_all(peak);
    lv_obj_set_style_bg_color(peak, lv_color_hex(0xFFEAC6), 0);
    lv_obj_set_style_bg_opa(peak, LV_OPA_40, 0);
    lv_obj_remove_flag(peak, LV_OBJ_FLAG_CLICKABLE);
    s_peak_objs[i] = peak;
  }
  update_spectrum_bars(nullptr, nullptr);
}

}  // namespace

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
  lv_obj_set_style_bg_color(s_root, lv_color_hex(0xEFDBC0), 0);
  lv_obj_set_style_bg_grad_color(s_root, lv_color_hex(0xDAB28C), 0);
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
  studio_add_backdrop(s_root);
  build_header(s_root);
  build_body(s_root);

  s_ui_timer = app_page_runtime_timer_create(APP_PAGE_AUDIO_SPECTRUM,
                                             update_ui_timer_cb,
                                             kUiUpdatePeriodMs, nullptr);
  esp_err_t ret = start_spectrum();
  if (ret != ESP_OK) {
    char text[96];
    snprintf(text, sizeof(text), "频谱启动失败: %s", esp_err_to_name(ret));
    set_status_text(text);
  }
  lv_obj_move_foreground(s_root);
}

extern "C" void audio_spectrum_page_exit(void) {
  if (!s_root) return;
  if (s_ui_timer) {
    app_page_runtime_timer_delete(&s_ui_timer);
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
