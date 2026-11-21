// -*- coding: utf-8 -*-
#include "app_assets.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "app_assets";

LV_FONT_DECLARE(app_font_dingtalk_20);
LV_FONT_DECLARE(app_font_alimama_40);
LV_FONT_DECLARE(lv_font_montserrat_24);

static lv_font_t s_title_40_font;
static bool s_init_done = false;

#if LVGL_VERSION_MAJOR >= 9
// ⚠️ LVGL9 的 lv_font_get_glyph_bitmap() 会把 A8 位图写进调用方提供的 draw_buf，
//    且内部第一句就是 draw_buf->data，传 NULL 直接 Load access fault
//    （lv_draw_buf_t::data 偏移 0x10，panic 的 MTVAL 就是 0x10）。
//    范例工程跑 LVGL8，这条分支从未被编译过，所以带着这个空指针一路留到这里。
//    lv_font_get_glyph_bitmap() 内部会强制把 req_raw_bitmap 清零，
//    所以拿不到"不需要缓冲的原始位图"，必须真给一块。
static bool glyph_bitmap_readable(lv_font_glyph_dsc_t *dsc) {
  if (dsc->box_w == 0 || dsc->box_h == 0) {
    return true;  // 空格一类字形本就没有位图，不算缺失
  }
  lv_draw_buf_t *buf =
      lv_draw_buf_create(dsc->box_w, dsc->box_h, LV_COLOR_FORMAT_A8, 0);
  if (!buf) {
    return false;
  }
  const bool ok = lv_font_get_glyph_bitmap(dsc, buf) != NULL;
  lv_draw_buf_destroy(buf);
  return ok;
}
#endif

static void verify_home_font_glyphs(void) {
  static const uint32_t required_codepoints[] = {
      0x526F, 0x5C4F, 0x97F3, 0x4E50, 0x804A, 0x5929, 0x65F6,
      0x949F, 0x6C14, 0x80A1, 0x7968, 0x6E38, 0x620F, 0x8BBE,
      0x7F6E, 0x7B49, 0x5F85, 0x6821, 0x65E0, 0x9521,
  };
  int missing = 0;
  int bitmap_missing = 0;
  for (size_t i = 0; i < sizeof(required_codepoints) / sizeof(required_codepoints[0]);
       i++) {
    lv_font_glyph_dsc_t dsc;
    memset(&dsc, 0, sizeof(dsc));
    if (!lv_font_get_glyph_dsc(&app_font_dingtalk_20, &dsc,
                               required_codepoints[i], 0)) {
      missing++;
      ESP_LOGW(TAG, "⚠️ 主页 25px 字体缺少字形: U+%04X",
               (unsigned)required_codepoints[i]);
      continue;
    }
#if LVGL_VERSION_MAJOR >= 9
    if (!glyph_bitmap_readable(&dsc)) {
      bitmap_missing++;
      ESP_LOGW(TAG, "⚠️ 主页 25px 字体位图不可读: U+%04X",
               (unsigned)required_codepoints[i]);
    }
    lv_font_glyph_release_draw_data(&dsc);
#else
    const uint8_t *bitmap =
        lv_font_get_glyph_bitmap(&app_font_dingtalk_20, required_codepoints[i]);
    if (!bitmap) {
      bitmap_missing++;
      ESP_LOGW(TAG, "⚠️ 主页 25px 字体位图不可读: U+%04X",
               (unsigned)required_codepoints[i]);
    }
#endif
  }
  ESP_LOGI(TAG, "✅ 主页 25px 字体自检完成: 缺字=%d 位图不可读=%d line_height=%d base_line=%d",
           missing, bitmap_missing, app_font_dingtalk_20.line_height,
           app_font_dingtalk_20.base_line);
}

esp_err_t app_assets_init(void) {
  if (s_init_done) {
    return ESP_OK;
  }

  const int64_t start_us = esp_timer_get_time();
  // 字体已全部编进固件（generated_assets/*.c），不再挂载素材分区。
  s_title_40_font = app_font_alimama_40;
  s_title_40_font.fallback = &app_font_dingtalk_20;
  verify_home_font_glyphs();
  s_init_done = true;
  ESP_LOGI(TAG,
           "✅ 素材已就绪: 字体=DingTalk25+Alimama40, 用时 %lld ms",
           (long long)((esp_timer_get_time() - start_us) / 1000));
  return ESP_OK;
}

const lv_font_t *app_assets_font_ui_25(void) {
  return &app_font_dingtalk_20;
}

const lv_font_t *app_assets_font_title_40(void) {
  return s_init_done ? &s_title_40_font : &app_font_dingtalk_20;
}

const lv_font_t *app_assets_font_number_24(void) {
  return &lv_font_montserrat_24;
}

const lv_font_t *app_assets_font_number_40(void) {
  return &app_font_alimama_40;
}

const lv_font_t *app_assets_font_body_25(void) {
  return app_assets_font_ui_25();
}

const lv_font_t *app_assets_get_font_20(void) {
  return app_assets_font_ui_25();
}

const lv_font_t *app_assets_get_font_40(void) {
  return app_assets_font_title_40();
}

const lv_font_t *app_assets_get_number_24(void) {
  return app_assets_font_number_24();
}

const lv_font_t *app_assets_get_number_40(void) {
  return app_assets_font_number_40();
}

const lv_font_t *app_assets_get_alimama_20(void) {
  return app_assets_font_body_25();
}

const lv_image_dsc_t *app_assets_get_image(app_image_id_t id) {
  (void)id;
  return NULL;
}
