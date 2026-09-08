// -*- coding: utf-8 -*-
/**
 * @file usb_display.c
 * @brief USB 副屏帧接收后的 LCD 直刷显示层
 */

#include "usb_display.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_assets.h"
#include "app_nav_button.h"
#include "app_page_runtime.h"
#include "board_display.h"
#include "driver/jpeg_decode.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lvgl.h"

#if LVGL_VERSION_MAJOR >= 9
#if LV_USE_TJPGD
#include "src/libs/tjpgd/tjpgd.h"
#define USB_DISPLAY_HAS_TJPGD 1
#else
// 🧩 只给副屏私有启用 TJpgDec，避免 LVGL 全局 JPG 解码器在主页创建图片时占用 main 栈
#undef LV_USE_TJPGD
#define LV_USE_TJPGD 1
#include "src/libs/tjpgd/tjpgd.h"
#include "src/libs/tjpgd/tjpgd.c"
#undef LV_USE_TJPGD
#define LV_USE_TJPGD 0
#define USB_DISPLAY_HAS_TJPGD 1
#endif
#else
#if LV_USE_SJPG
#include "src/extra/libs/sjpg/tjpgd.h"
#define USB_DISPLAY_HAS_TJPGD 1
#else
// 🧩 LVGL8 的 TJpgDec 由 SJPG 宏保护，这里仅在副屏文件内私有启用
#undef LV_USE_SJPG
#define LV_USE_SJPG 1
#include "src/extra/libs/sjpg/tjpgd.h"
#include "src/extra/libs/sjpg/tjpgd.c"
#undef LV_USE_SJPG
#define LV_USE_SJPG 0
#define USB_DISPLAY_HAS_TJPGD 1
#endif
#endif

static const char *TAG = "usb_display";
#define USB_DISPLAY_STRIPE_H 16
#define USB_DISPLAY_SW_JPEG_WORK_BYTES 4096

static bool s_initialized = false;
static bool s_attached = false;
static bool s_hw_jpeg_disabled = true;
static jpeg_decoder_handle_t s_jpeg_decoder = NULL;
static uint16_t *s_decode_buf = NULL;
static uint8_t *s_rgb888_buf = NULL;
static uint8_t *s_sw_jpeg_rgb_buf = NULL;
static uint8_t *s_sw_jpeg_work_buf = NULL;
static uint16_t s_src_x_by_dst_y[USB_DISPLAY_PHYSICAL_H];
static uint32_t s_src_row_by_dst_x[USB_DISPLAY_PHYSICAL_W];
static uint16_t s_map_width = 0;
static uint16_t s_map_height = 0;
static lv_obj_t *s_root = NULL;
static lv_obj_t *s_status_label = NULL;
static void (*s_back_cb)(void *user_ctx) = NULL;
static void *s_back_user_ctx = NULL;
// 📊 帧率统计，detach 后归零避免下一次 attach 报告错误值
static int s_fps_count = 0;
static int64_t s_fps_start_time = 0;
static bool s_logged_first_draw = false;

// 🔒 保护按需申请的 PSRAM 缓冲与 JPEG 资源（draw_frame 写入 vs detach 释放）。
// USB rx 任务在 draw_frame 全程持有该锁，detach 阻塞等到锁后才回收资源。
static SemaphoreHandle_t s_buffers_lock = NULL;

static void ensure_buffers_lock(void) {
  static portMUX_TYPE init_mux = portMUX_INITIALIZER_UNLOCKED;
  taskENTER_CRITICAL(&init_mux);
  bool need_create = (s_buffers_lock == NULL);
  taskEXIT_CRITICAL(&init_mux);

  SemaphoreHandle_t new_lock = need_create ? xSemaphoreCreateMutex() : NULL;

  taskENTER_CRITICAL(&init_mux);
  if (s_buffers_lock == NULL && new_lock) {
    s_buffers_lock = new_lock;
    new_lock = NULL;
  }
  taskEXIT_CRITICAL(&init_mux);

  if (new_lock) {
    vSemaphoreDelete(new_lock);
  }
}

static inline bool buffers_lock_take(uint32_t timeout_ms) {
  ensure_buffers_lock();
  if (!s_buffers_lock) return false;
  TickType_t ticks = (timeout_ms == UINT32_MAX) ? portMAX_DELAY
                                                : pdMS_TO_TICKS(timeout_ms);
  return xSemaphoreTake(s_buffers_lock, ticks) == pdTRUE;
}

static inline void buffers_lock_give(void) {
  if (s_buffers_lock) {
    xSemaphoreGive(s_buffers_lock);
  }
}

static const size_t s_decode_bytes =
    USB_DISPLAY_LOGICAL_W * USB_DISPLAY_LOGICAL_H * sizeof(uint16_t);
static const size_t s_rgb888_bytes =
    USB_DISPLAY_PHYSICAL_W * USB_DISPLAY_STRIPE_H * 3;
static const size_t s_sw_jpeg_rgb_bytes =
    USB_DISPLAY_LOGICAL_W * USB_DISPLAY_LOGICAL_H * 3;

static jpeg_decode_cfg_t s_decode_cfg = {
    .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
    .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
};

static void set_status_text(const char *text) {
  if (s_status_label && text) {
    lv_label_set_text(s_status_label, text);
  }
}

static void apply_status_async(void *arg) {
  // 🧵 异步状态文本：strdup 出来的副本，回调结束统一释放，避免静态缓冲并发覆写
  char *text = (char *)arg;
  if (!text) {
    return;
  }
  set_status_text(text);
  free(text);
}

static void log_spiram_snapshot(const char *stage) {
  ESP_LOGI(TAG, "📊 %s PSRAM 可用=%u 最大连续=%u", stage,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
}

static void show_statusf(const char *prefix, esp_err_t err) {
  static char err_text[128];
  snprintf(err_text, sizeof(err_text), "%s: %s", prefix, esp_err_to_name(err));
  set_status_text(err_text);
  ESP_LOGE(TAG, "%s", err_text);
}

// 🧹 释放硬件 JPEG 引擎与解码缓冲，软件回退或 detach 时调用
static void jpeg_hw_release(void) {
  if (s_decode_buf) {
    free(s_decode_buf);
    s_decode_buf = NULL;
  }
  if (s_jpeg_decoder) {
    jpeg_del_decoder_engine(s_jpeg_decoder);
    s_jpeg_decoder = NULL;
  }
}

static esp_err_t ensure_jpeg_engine(void) {
  if (s_jpeg_decoder) {
    return ESP_OK;
  }

  // 🧩 JPEG 硬件解码器依赖内部 RAM/DMA2D 资源，仅在 JPG 帧到达时按需创建
  ESP_LOGI(TAG, "🧩 按需初始化 JPEG 解码器");
  jpeg_decode_engine_cfg_t decode_eng_cfg = {
      .intr_priority = 1,
      .timeout_ms = 80,
  };
  esp_err_t ret = jpeg_new_decoder_engine(&decode_eng_cfg, &s_jpeg_decoder);
  if (ret != ESP_OK) {
    show_statusf("JPEG 解码器创建失败", ret);
    return ret;
  }

  ESP_LOGI(TAG, "✅ JPEG 解码器已创建");
  return ESP_OK;
}

static inline void write_rgb888(uint8_t *dst, int offset, uint8_t r, uint8_t g,
                                uint8_t b) {
  dst[offset + 0] = b;
  dst[offset + 1] = g;
  dst[offset + 2] = r;
}

static inline void write_rgb565_as_rgb888(uint16_t color, uint8_t *dst,
                                          int offset) {
  uint8_t r5 = (uint8_t)((color >> 11) & 0x1f);
  uint8_t g6 = (uint8_t)((color >> 5) & 0x3f);
  uint8_t b5 = (uint8_t)(color & 0x1f);

  dst[offset + 0] = (uint8_t)((b5 << 3) | (b5 >> 2));
  dst[offset + 1] = (uint8_t)((g6 << 2) | (g6 >> 4));
  dst[offset + 2] = (uint8_t)((r5 << 3) | (r5 >> 2));
}

static void update_scale_map(uint16_t width, uint16_t height) {
  if (s_map_width == width && s_map_height == height) {
    return;
  }

  for (int dst_y = 0; dst_y < USB_DISPLAY_PHYSICAL_H; dst_y++) {
    s_src_x_by_dst_y[dst_y] =
        width - 1 - ((uint32_t)dst_y * width / USB_DISPLAY_PHYSICAL_H);
  }

  for (int dst_x = 0; dst_x < USB_DISPLAY_PHYSICAL_W; dst_x++) {
    uint32_t src_y = (uint32_t)dst_x * height / USB_DISPLAY_PHYSICAL_W;
    s_src_row_by_dst_x[dst_x] = src_y * width;
  }

  s_map_width = width;
  s_map_height = height;
  ESP_LOGI(TAG, "📊 已更新副屏缩放旋转映射: %ux%u -> %ux%u", width, height,
           USB_DISPLAY_PHYSICAL_W, USB_DISPLAY_PHYSICAL_H);
}

static void fill_standby_pattern(uint8_t *dst, int start_y, int rows) {
  static const uint8_t colors[][3] = {
      {255, 0, 0},     {255, 255, 0}, {0, 255, 0},   {0, 255, 255},
      {0, 0, 255},     {255, 0, 255}, {255, 255, 255}, {128, 128, 128},
  };

  for (int y = 0; y < rows; y++) {
    int phys_y = start_y + y;
    for (int x = 0; x < USB_DISPLAY_PHYSICAL_W; x++) {
      int color_index =
          (x * (int)(sizeof(colors) / sizeof(colors[0]))) / USB_DISPLAY_PHYSICAL_W;
      uint8_t r = colors[color_index][0];
      uint8_t g = colors[color_index][1];
      uint8_t b = colors[color_index][2];

      if (x < 6 || x >= USB_DISPLAY_PHYSICAL_W - 6 || phys_y < 6 ||
          phys_y >= USB_DISPLAY_PHYSICAL_H - 6) {
        r = 255;
        g = 255;
        b = 255;
      } else if ((x > USB_DISPLAY_PHYSICAL_W / 2 - 2 &&
                  x < USB_DISPLAY_PHYSICAL_W / 2 + 2) ||
                 (phys_y > USB_DISPLAY_PHYSICAL_H / 2 - 2 &&
                  phys_y < USB_DISPLAY_PHYSICAL_H / 2 + 2)) {
        r = 0;
        g = 0;
        b = 0;
      }

      write_rgb888(dst, (y * USB_DISPLAY_PHYSICAL_W + x) * 3, r, g, b);
    }
  }
}

static bool is_valid_frame_shape(uint32_t len, uint16_t width,
                                 uint16_t height) {
  uint32_t pixels = (uint32_t)width * height;
  uint32_t max_pixels = (uint32_t)USB_DISPLAY_LOGICAL_W * USB_DISPLAY_LOGICAL_H;
  if (width == 0 || height == 0 || pixels > max_pixels) {
    ESP_LOGW(TAG, "⚠️ 丢弃尺寸超限帧: %ux%u, len=%" PRIu32, width, height,
             len);
    return false;
  }
  return true;
}

static esp_err_t flush_rgb888_stripe(int start_y, int rows) {
  esp_lcd_panel_handle_t panel = board_display_get_panel();
  ESP_RETURN_ON_FALSE(panel, ESP_FAIL, TAG, "❌ 获取 LCD 面板失败");
  if (!board_display_panel_lock(1000)) {
    ESP_LOGW(TAG, "⚠️ USB 副屏等待 LCD 面板直刷锁超时");
    return ESP_ERR_TIMEOUT;
  }
  esp_err_t ret = esp_lcd_panel_draw_bitmap(
      panel, 0, start_y, USB_DISPLAY_PHYSICAL_W, start_y + rows,
      s_rgb888_buf);
  board_display_panel_unlock();
  return ret;
}

static esp_err_t draw_standby_pattern(void) {
  for (int y = 0; y < USB_DISPLAY_PHYSICAL_H; y += USB_DISPLAY_STRIPE_H) {
    int rows = USB_DISPLAY_PHYSICAL_H - y;
    if (rows > USB_DISPLAY_STRIPE_H) rows = USB_DISPLAY_STRIPE_H;
    fill_standby_pattern(s_rgb888_buf, y, rows);
    ESP_RETURN_ON_ERROR(flush_rgb888_stripe(y, rows), TAG,
                        "❌ 待机彩条条带绘制失败");
  }
  return ESP_OK;
}

static void create_standby_preview(lv_obj_t *parent) {
  static const uint32_t colors[] = {
      0xFF0000, 0xFFFF00, 0x00FF00, 0x00FFFF,
      0x0000FF, 0xFF00FF, 0xFFFFFF, 0x808080,
  };

  lv_obj_t *preview = lv_obj_create(parent);
  lv_obj_remove_style_all(preview);
  lv_obj_set_size(preview, 780, 250);
  lv_obj_align(preview, LV_ALIGN_CENTER, 0, -12);
  lv_obj_set_style_bg_color(preview, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(preview, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(preview, 4, 0);
  lv_obj_set_style_border_color(preview, lv_color_hex(0xFFFFFF), 0);
  lv_obj_remove_flag(preview, LV_OBJ_FLAG_SCROLLABLE);

  const int32_t stripe_w = 780 / 8;
  for (int i = 0; i < 8; ++i) {
    lv_obj_t *stripe = lv_obj_create(preview);
    lv_obj_remove_style_all(stripe);
    lv_obj_set_size(stripe, (i == 7) ? (780 - stripe_w * 7) : stripe_w, 250);
    lv_obj_set_pos(stripe, i * stripe_w, 0);
    lv_obj_set_style_bg_color(stripe, lv_color_hex(colors[i]), 0);
    lv_obj_set_style_bg_opa(stripe, LV_OPA_COVER, 0);
    lv_obj_remove_flag(stripe, LV_OBJ_FLAG_SCROLLABLE);
  }

  lv_obj_t *vline = lv_obj_create(preview);
  lv_obj_remove_style_all(vline);
  lv_obj_set_size(vline, 4, 250);
  lv_obj_set_pos(vline, 388, 0);
  lv_obj_set_style_bg_color(vline, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(vline, LV_OPA_COVER, 0);

  lv_obj_t *hline = lv_obj_create(preview);
  lv_obj_remove_style_all(hline);
  lv_obj_set_size(hline, 780, 4);
  lv_obj_set_pos(hline, 0, 123);
  lv_obj_set_style_bg_color(hline, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(hline, LV_OPA_COVER, 0);
}

static esp_err_t draw_rgb565_to_lcd(const uint16_t *src, uint16_t width,
                                    uint16_t height) {
  update_scale_map(width, height);

  for (int stripe_y = 0; stripe_y < USB_DISPLAY_PHYSICAL_H;
       stripe_y += USB_DISPLAY_STRIPE_H) {
    int rows = USB_DISPLAY_PHYSICAL_H - stripe_y;
    if (rows > USB_DISPLAY_STRIPE_H) rows = USB_DISPLAY_STRIPE_H;

    for (int y = 0; y < rows; y++) {
      int dst_y = stripe_y + y;
      uint32_t src_x = s_src_x_by_dst_y[dst_y];
      uint8_t *dst_line = s_rgb888_buf + y * USB_DISPLAY_PHYSICAL_W * 3;
      for (int dst_x = 0; dst_x < USB_DISPLAY_PHYSICAL_W; dst_x++) {
        write_rgb565_as_rgb888(src[s_src_row_by_dst_x[dst_x] + src_x],
                               dst_line, dst_x * 3);
      }
    }

    ESP_RETURN_ON_ERROR(flush_rgb888_stripe(stripe_y, rows), TAG,
                        "❌ RGB565 条带刷新失败");
  }
  return ESP_OK;
}

static esp_err_t draw_rgb888_to_lcd(const uint8_t *src, uint16_t width,
                                    uint16_t height) {
  update_scale_map(width, height);

  for (int stripe_y = 0; stripe_y < USB_DISPLAY_PHYSICAL_H;
       stripe_y += USB_DISPLAY_STRIPE_H) {
    int rows = USB_DISPLAY_PHYSICAL_H - stripe_y;
    if (rows > USB_DISPLAY_STRIPE_H) rows = USB_DISPLAY_STRIPE_H;

    for (int y = 0; y < rows; y++) {
      int dst_y = stripe_y + y;
      uint32_t src_x = s_src_x_by_dst_y[dst_y];
      uint8_t *dst_line = s_rgb888_buf + y * USB_DISPLAY_PHYSICAL_W * 3;
      for (int dst_x = 0; dst_x < USB_DISPLAY_PHYSICAL_W; dst_x++) {
        uint32_t src_offset = (s_src_row_by_dst_x[dst_x] + src_x) * 3;
        write_rgb888(dst_line, dst_x * 3, src[src_offset + 0],
                     src[src_offset + 1], src[src_offset + 2]);
      }
    }

    ESP_RETURN_ON_ERROR(flush_rgb888_stripe(stripe_y, rows), TAG,
                        "❌ RGB888 条带刷新失败");
  }
  return ESP_OK;
}

#if USB_DISPLAY_HAS_TJPGD
typedef struct {
  const uint8_t *data;
  size_t len;
  size_t offset;
  uint8_t *rgb;
  uint16_t width;
  uint16_t height;
} sw_jpeg_session_t;

static size_t sw_jpeg_input_cb(JDEC *jd, uint8_t *buff, size_t nbyte) {
  sw_jpeg_session_t *session = (sw_jpeg_session_t *)jd->device;
  if (!session || session->offset >= session->len) {
    return 0;
  }

  size_t remaining = session->len - session->offset;
  size_t read_len = nbyte < remaining ? nbyte : remaining;
  if (buff && read_len > 0) {
    memcpy(buff, session->data + session->offset, read_len);
  }
  session->offset += read_len;
  return read_len;
}

static int sw_jpeg_output_cb(JDEC *jd, void *bitmap, JRECT *rect) {
  sw_jpeg_session_t *session = (sw_jpeg_session_t *)jd->device;
  if (!session || !bitmap || !rect || !session->rgb) {
    return 0;
  }

  uint32_t block_w = (uint32_t)rect->right - rect->left + 1;
  uint8_t *src = (uint8_t *)bitmap;
  for (uint32_t y = rect->top; y <= rect->bottom; y++) {
    if (y >= session->height || rect->left >= session->width) {
      break;
    }

    uint32_t copy_w = block_w;
    if (rect->left + copy_w > session->width) {
      copy_w = session->width - rect->left;
    }

    uint8_t *dst_line =
        session->rgb + ((uint32_t)y * session->width + rect->left) * 3;
    const uint8_t *src_line = src + (y - rect->top) * block_w * 3;
    memcpy(dst_line, src_line, copy_w * 3);
  }

  return 1;
}

static esp_err_t ensure_sw_jpeg_buffers(void) {
  if (!s_sw_jpeg_rgb_buf) {
    s_sw_jpeg_rgb_buf = heap_caps_malloc(
        s_sw_jpeg_rgb_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_sw_jpeg_rgb_buf) {
      log_spiram_snapshot("软件 JPEG RGB888 缓冲申请失败");
      set_status_text("软件 JPEG 缓冲申请失败: ESP_ERR_NO_MEM");
      return ESP_ERR_NO_MEM;
    }
  }

  if (!s_sw_jpeg_work_buf) {
    // 🧩 TJpgDec 只做 CPU 解码，工作池放入 PSRAM，避开硬件 JPEG 的内部 DMA 限制
    s_sw_jpeg_work_buf = heap_caps_malloc(
        USB_DISPLAY_SW_JPEG_WORK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_sw_jpeg_work_buf) {
      log_spiram_snapshot("软件 JPEG 工作池申请失败");
      set_status_text("软件 JPEG 工作池申请失败: ESP_ERR_NO_MEM");
      return ESP_ERR_NO_MEM;
    }
  }

  return ESP_OK;
}

static esp_err_t draw_jpeg_software_to_lcd(const uint8_t *buf, uint32_t len,
                                           uint16_t header_width,
                                           uint16_t header_height) {
  ESP_RETURN_ON_ERROR(ensure_sw_jpeg_buffers(), TAG,
                      "❌ 软件 JPEG 缓冲初始化失败");

  sw_jpeg_session_t session = {
      .data = buf,
      .len = len,
      .offset = 0,
      .rgb = s_sw_jpeg_rgb_buf,
      .width = header_width,
      .height = header_height,
  };

  JDEC jd;
  JRESULT rc = jd_prepare(&jd, sw_jpeg_input_cb, s_sw_jpeg_work_buf,
                          USB_DISPLAY_SW_JPEG_WORK_BYTES, &session);
  if (rc != JDR_OK) {
    ESP_LOGW(TAG, "⚠️ 软件 JPEG 准备失败: %d", rc);
    set_status_text("软件 JPEG 解码准备失败");
    return ESP_FAIL;
  }

  if (jd.width != header_width || jd.height != header_height) {
    ESP_LOGI(TAG, "📊 JPG 实际尺寸修正: header=%ux%u jpeg=%ux%u",
             header_width, header_height, jd.width, jd.height);
    if (!is_valid_frame_shape(len, jd.width, jd.height)) {
      set_status_text("JPG 实际尺寸超限，已跳过");
      return ESP_ERR_INVALID_SIZE;
    }
    session.width = jd.width;
    session.height = jd.height;
  }

  size_t need_bytes = (size_t)session.width * session.height * 3;
  if (need_bytes > s_sw_jpeg_rgb_bytes) {
    ESP_LOGW(TAG, "⚠️ 软件 JPEG 输出缓冲不足: %u/%u",
             (unsigned)need_bytes, (unsigned)s_sw_jpeg_rgb_bytes);
    set_status_text("软件 JPEG 输出尺寸过大，已跳过");
    return ESP_ERR_INVALID_SIZE;
  }

  rc = jd_decomp(&jd, sw_jpeg_output_cb, 0);
  if (rc != JDR_OK) {
    ESP_LOGW(TAG, "⚠️ 软件 JPEG 解码失败: %d", rc);
    set_status_text("软件 JPEG 解码失败");
    return ESP_FAIL;
  }

  static bool logged_sw_jpeg_path = false;
  if (!logged_sw_jpeg_path) {
    ESP_LOGI(TAG, "🎨 软件 JPEG 已解码，按 RGB888 转换后直推 LCD: %ux%u",
             session.width, session.height);
    logged_sw_jpeg_path = true;
  }

  // 🎨 TJpgDec 的 JD_FORMAT=0 输出 RGB888，沿用范例的 RGB -> 面板字节序转换。
  return draw_rgb888_to_lcd(session.rgb, session.width, session.height);
}
#else
static esp_err_t draw_jpeg_software_to_lcd(const uint8_t *buf, uint32_t len,
                                           uint16_t header_width,
                                           uint16_t header_height) {
  LV_UNUSED(buf);
  LV_UNUSED(len);
  LV_UNUSED(header_width);
  LV_UNUSED(header_height);
  ESP_LOGW(TAG, "⚠️ LVGL TJpgDec 未启用，无法软件解码 JPG");
  set_status_text("软件 JPEG 解码未启用");
  return ESP_ERR_NOT_SUPPORTED;
}
#endif

static esp_err_t ensure_jpeg_decoder(void) {
  if (s_jpeg_decoder && s_decode_buf) {
    return ESP_OK;
  }

  esp_err_t engine_ret = ensure_jpeg_engine();
  if (engine_ret != ESP_OK) {
    ESP_LOGW(TAG, "⚠️ JPEG 解码器创建失败，丢弃 JPG 帧: %s",
             esp_err_to_name(engine_ret));
    return engine_ret;
  }
  ESP_LOGI(TAG, "💾 首帧 JPG 到达，按需申请 JPEG 解码缓冲");
  log_spiram_snapshot("JPEG 解码缓冲申请前");

  if (s_decode_buf) {
    return ESP_OK;
  }

  esp_err_t ret = ESP_OK;
  if (!s_jpeg_decoder) {
    ret = ESP_ERR_INVALID_STATE;
    show_statusf("JPEG 解码器未就绪", ret);
    return ret;
  }

  size_t decode_malloc_size = 0;
  jpeg_decode_memory_alloc_cfg_t out_mem_cfg = {
      .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER,
  };
  s_decode_buf = (uint16_t *)jpeg_alloc_decoder_mem(
      s_decode_bytes, &out_mem_cfg, &decode_malloc_size);
  if (!s_decode_buf) {
    log_spiram_snapshot("JPEG 解码缓冲申请失败");
    set_status_text("JPEG 解码缓冲申请失败: ESP_ERR_NO_MEM");
    // 🧹 解码缓冲申请失败回退到软件解码：释放已创建的硬件引擎，避免资源闲置
    if (s_jpeg_decoder) {
      jpeg_del_decoder_engine(s_jpeg_decoder);
      s_jpeg_decoder = NULL;
    }
    return ESP_ERR_NO_MEM;
  }

  memset(s_decode_buf, 0, s_decode_bytes);
  ESP_LOGI(TAG, "✅ JPEG 解码器已就绪，解码缓冲 %" PRIu32 " 字节",
           (uint32_t)s_decode_bytes);
  log_spiram_snapshot("JPEG 解码器初始化后");
  return ESP_OK;
}

static void back_clicked_cb(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (s_back_cb) {
    s_back_cb(s_back_user_ctx);
  }
}

static void page_gesture_cb(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_GESTURE) return;
  lv_indev_t *indev = lv_indev_active();
  if (!indev) return;
  lv_dir_t dir = lv_indev_get_gesture_dir(indev);
  if (dir == LV_DIR_TOP || dir == LV_DIR_BOTTOM) {
    ESP_LOGI(TAG, "🖐️ USB 副屏页%s滑返回主页",
             dir == LV_DIR_TOP ? "上" : "下");
    if (s_back_cb) {
      s_back_cb(s_back_user_ctx);
    }
    lv_indev_wait_release(indev);
  }
}

esp_err_t usb_display_init(void) {
  if (s_initialized) return ESP_OK;

  ESP_LOGI(TAG, "🖥️ 初始化 USB 副屏页面直刷条带缓冲，逻辑分辨率 %dx%d",
           USB_DISPLAY_LOGICAL_W, USB_DISPLAY_LOGICAL_H);
  log_spiram_snapshot("副屏初始化前");

  s_rgb888_buf =
      heap_caps_malloc(s_rgb888_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!s_rgb888_buf) {
    log_spiram_snapshot("RGB888 条带输出缓冲申请失败");
    return ESP_ERR_NO_MEM;
  }

  s_initialized = true;
  ESP_LOGI(TAG, "✅ USB 副屏页面直刷缓冲已就绪，条带输出缓冲 %" PRIu32
                " 字节，JPEG 解码器和解码缓冲将按需申请",
           (uint32_t)s_rgb888_bytes);
  log_spiram_snapshot("副屏初始化后");
  return ESP_OK;
}

esp_err_t usb_display_attach(lv_obj_t *parent) {
  if (s_root) return ESP_OK;

  lv_obj_t *layer = lv_layer_top();
  s_root = lv_obj_create(layer ? layer : parent);
  lv_obj_remove_style_all(s_root);
  lv_obj_set_size(s_root, LV_PCT(100), LV_PCT(100));
  lv_obj_align(s_root, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(s_root, lv_color_hex(0x06080D), 0);
  lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
  lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(s_root, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(s_root, page_gesture_cb, LV_EVENT_GESTURE, NULL);

  lv_obj_t *hint = lv_label_create(s_root);
  lv_label_set_text(hint, "USB DISPLAY");
  lv_obj_set_style_text_color(hint, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(hint, app_assets_font_ui_25(), 0);
  lv_obj_align(hint, LV_ALIGN_TOP_LEFT, 16, 12);

  create_standby_preview(s_root);

  app_nav_button_create_home(s_root, LV_ALIGN_TOP_RIGHT, -16, 12,
                             back_clicked_cb, NULL);

  s_status_label = lv_label_create(s_root);
  lv_obj_set_width(s_status_label, 720);
  lv_obj_set_style_text_color(s_status_label, lv_color_hex(0xD8E2F2), 0);
  lv_obj_set_style_text_font(s_status_label, app_assets_font_ui_25(), 0);
  lv_obj_set_style_text_align(s_status_label, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_text(s_status_label, "正在初始化 USB 副屏...");
  lv_obj_align(s_status_label, LV_ALIGN_BOTTOM_MID, 0, -34);
  lv_obj_move_foreground(s_root);

  esp_err_t init_err = usb_display_init();
  if (init_err != ESP_OK) {
    static char err_text[96];
    snprintf(err_text, sizeof(err_text), "USB 副屏初始化失败: %s",
             esp_err_to_name(init_err));
    set_status_text(err_text);
    ESP_LOGE(TAG, "%s", err_text);
    return init_err;
  }

  s_attached = true;
  const int64_t standby_start_us = esp_timer_get_time();
  esp_err_t draw_err = draw_standby_pattern();
  if (draw_err != ESP_OK) {
    static char err_text[96];
    snprintf(err_text, sizeof(err_text), "USB 副屏待机画面绘制失败: %s",
             esp_err_to_name(draw_err));
    set_status_text(err_text);
    ESP_LOGE(TAG, "%s", err_text);
    return draw_err;
  }
  const int64_t standby_us = esp_timer_get_time() - standby_start_us;
  const uint32_t standby_pixels =
      USB_DISPLAY_PHYSICAL_W * USB_DISPLAY_PHYSICAL_H;
  board_display_perf_record_direct_frame("usb_standby", standby_pixels,
                                         standby_pixels * 3, standby_us);
  ESP_LOGI(TAG, "📊 USB 副屏待机直刷耗时: %lld ms",
           (long long)(standby_us / 1000));

  set_status_text("等待 Windows 驱动推送画面...");
  ESP_LOGI(TAG, "🖥️ USB 副屏页面已挂载，等待 Windows 驱动推送画面");
  return ESP_OK;
}

void usb_display_detach(void) {
  // 🛡️ 先关闭对外接收开关，再阻塞等待 s_buffers_lock，确保任何正在进行的
  // draw_frame 完成后才回收按需申请的 PSRAM/JPEG 资源，避免 USB rx 任务里
  // 的 memcpy(s_rgb888_buf, ...) / esp_lcd_panel_draw_bitmap 出现 UAF。
  s_attached = false;
  s_initialized = false;

  bool got_lock = buffers_lock_take(3000);

  if (s_root) {
    lv_obj_delete(s_root);
    s_root = NULL;
    s_status_label = NULL;
  }

  // 🧹 释放按需申请的 PSRAM 缓冲与 JPEG 解码资源
  // detach 是页面退出语义，全部回收以便下次 attach 重新按需申请。
  jpeg_hw_release();
  if (s_rgb888_buf) {
    heap_caps_free(s_rgb888_buf);
    s_rgb888_buf = NULL;
  }
  if (s_sw_jpeg_rgb_buf) {
    heap_caps_free(s_sw_jpeg_rgb_buf);
    s_sw_jpeg_rgb_buf = NULL;
  }
  if (s_sw_jpeg_work_buf) {
    heap_caps_free(s_sw_jpeg_work_buf);
    s_sw_jpeg_work_buf = NULL;
  }

  // 🔄 状态量复位，避免下次 attach 复用陈旧的 FPS 起点与首帧标记
  s_hw_jpeg_disabled = true;
  s_map_width = 0;
  s_map_height = 0;
  s_fps_count = 0;
  s_fps_start_time = 0;
  s_logged_first_draw = false;

  if (got_lock) {
    buffers_lock_give();
  } else {
    ESP_LOGW(TAG, "⚠️ detach 等待副屏缓冲锁超时，已强制释放");
  }
  log_spiram_snapshot("副屏 detach 后");
}

void usb_display_set_back_cb(void (*cb)(void *user_ctx), void *user_ctx) {
  s_back_cb = cb;
  s_back_user_ctx = user_ctx;
}

void usb_display_show_status(const char *text) {
  if (!text || !s_status_label) {
    return;
  }
  // 🧵 strdup 一份独立副本传给异步回调，避免并发覆写丢失消息
  char *copy = strdup(text);
  if (!copy) {
    return;
  }
  esp_err_t err = app_page_runtime_lvgl_async_call(apply_status_async, copy);
  if (err != ESP_OK) {
    free(copy);
  }
}

void usb_display_draw_frame(uint8_t type, uint8_t *buf, uint32_t len,
                            uint16_t width, uint16_t height) {
  if (!s_initialized || !s_attached || !buf || !len ||
      !is_valid_frame_shape(len, width, height)) {
    return;
  }

  // 🔒 全程持锁，保证按需申请的 PSRAM 缓冲（s_rgb888_buf / s_decode_buf /
  // s_sw_jpeg_*）和 JPEG 解码器在本函数返回前不会被 detach 释放
  if (!buffers_lock_take(1000)) {
    ESP_LOGW(TAG, "⚠️ draw_frame 等待副屏缓冲锁超时，丢弃此帧");
    return;
  }

  // 拿锁后再次确认：detach 可能正好在 buffers_lock_take 之前完成
  if (!s_initialized || !s_attached || !s_rgb888_buf) {
    buffers_lock_give();
    return;
  }

  const int64_t frame_start_us = esp_timer_get_time();
  bool aborted = false;

  if (type == USB_DISPLAY_FRAME_JPG) {
    bool drawn = false;
    if (!s_hw_jpeg_disabled) {
      esp_err_t init_ret = ensure_jpeg_decoder();
      if (init_ret == ESP_OK) {
        uint32_t out_size = 0;
        esp_err_t ret = jpeg_decoder_process(
            s_jpeg_decoder, &s_decode_cfg, buf, len, (uint8_t *)s_decode_buf,
            (uint32_t)s_decode_bytes, &out_size);
        if (ret == ESP_OK) {
          if (draw_rgb565_to_lcd(s_decode_buf, width, height) != ESP_OK) {
            aborted = true;
          } else {
            drawn = true;
          }
        } else {
          ESP_LOGW(TAG, "⚠️ 硬件 JPEG 解码失败，切换软件解码: %s",
                   esp_err_to_name(ret));
          s_hw_jpeg_disabled = true;
          // 🧹 切换软件解码后硬件引擎和缓冲不会再使用，立即回收
          jpeg_hw_release();
        }
      } else {
        ESP_LOGW(TAG, "⚠️ 硬件 JPEG 不可用，切换软件解码: %s",
                 esp_err_to_name(init_ret));
        s_hw_jpeg_disabled = true;
        jpeg_hw_release();
      }
    }

    if (!aborted && !drawn &&
        draw_jpeg_software_to_lcd(buf, len, width, height) != ESP_OK) {
      aborted = true;
    }
  } else if (type == USB_DISPLAY_FRAME_RGB565) {
    uint32_t expected = (uint32_t)width * height * 2;
    if (len < expected) {
      ESP_LOGW(TAG, "⚠️ RGB565 帧长度不足: %" PRIu32 "/%" PRIu32, len,
               expected);
      aborted = true;
    } else if (draw_rgb565_to_lcd((const uint16_t *)buf, width, height) !=
               ESP_OK) {
      aborted = true;
    }
  } else if (type == USB_DISPLAY_FRAME_RGB888) {
    uint32_t expected = (uint32_t)width * height * 3;
    if (len < expected) {
      ESP_LOGW(TAG, "⚠️ RGB888 帧长度不足: %" PRIu32 "/%" PRIu32, len,
               expected);
      aborted = true;
    } else if (draw_rgb888_to_lcd(buf, width, height) != ESP_OK) {
      aborted = true;
    }
  } else {
    ESP_LOGW(TAG, "⚠️ 暂不支持的帧类型: %u", type);
    aborted = true;
  }

  if (!aborted) {
    board_display_perf_record_direct_frame("usb_display",
                                           (uint32_t)width * height, len,
                                           esp_timer_get_time() -
                                               frame_start_us);

    if (!s_logged_first_draw) {
      ESP_LOGI(TAG, "🖥️ 首帧已输出到 LCD: type=%u len=%" PRIu32, type, len);
      s_logged_first_draw = true;
    }

    s_fps_count++;
    if (s_fps_count == 50) {
      int64_t now = esp_timer_get_time();
      if (s_fps_start_time != 0) {
        ESP_LOGI(TAG, "📊 USB 副屏输出帧率: %.2f FPS",
                 1000000.0f / ((now - s_fps_start_time) / 50.0f));
      }
      s_fps_start_time = now;
      s_fps_count = 0;
    }
  }

  buffers_lock_give();
}
