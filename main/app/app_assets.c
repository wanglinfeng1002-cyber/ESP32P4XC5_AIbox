// -*- coding: utf-8 -*-
#include "app_assets.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "app_static_images.h"
#include "esp_log.h"
#include "esp_spiffs.h"
#include "esp_timer.h"

static const char *TAG = "app_assets";

LV_FONT_DECLARE(app_font_dingtalk_40);
LV_FONT_DECLARE(app_font_dingtalk_20);
LV_FONT_DECLARE(lv_font_alimama_20);
LV_FONT_DECLARE(lv_font_bebas_320);
LV_FONT_DECLARE(lv_font_montserrat_24);
LV_FONT_DECLARE(lv_font_montserrat_40);

static bool s_init_done = false;

static esp_err_t mount_app_assets_fs(void) {
  esp_vfs_spiffs_conf_t conf = {
      .base_path = "/app_assets",
      .partition_label = "app_assets",
      .max_files = 4,
      .format_if_mount_failed = false,
  };

  esp_err_t err = esp_vfs_spiffs_register(&conf);
  if (err == ESP_ERR_INVALID_STATE) {
    return ESP_OK;
  }
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "⚠️ app_assets 分区挂载失败: %s", esp_err_to_name(err));
    return err;
  }

  size_t total = 0;
  size_t used = 0;
  err = esp_spiffs_info("app_assets", &total, &used);
  if (err == ESP_OK) {
    ESP_LOGI(TAG, "💾 app_assets 已挂载: used=%u total=%u",
             (unsigned)used, (unsigned)total);
  } else {
    ESP_LOGW(TAG, "⚠️ app_assets 信息读取失败: %s", esp_err_to_name(err));
  }
  return ESP_OK;
}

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
  esp_err_t mount_err = mount_app_assets_fs();
  if (mount_err == ESP_OK) {
    ESP_LOGI(TAG, "✅ 25px 字体使用 C 数组，素材分区 bin 仅保留为资源文件");
  }
  verify_home_font_glyphs();
  s_init_done = true;
  ESP_LOGI(TAG,
           "✅ 素材已就绪: 字体=DingTalk25/DingTalk40, 图片=%u, 用时 %lld ms",
           (unsigned)app_static_images_count(),
           (long long)((esp_timer_get_time() - start_us) / 1000));
  return ESP_OK;
}

const lv_font_t *app_assets_font_ui_25(void) {
  return &app_font_dingtalk_20;
}

const lv_font_t *app_assets_font_title_40(void) {
  return &app_font_dingtalk_40;
}

const lv_font_t *app_assets_font_number_24(void) {
  return &lv_font_montserrat_24;
}

const lv_font_t *app_assets_font_number_40(void) {
  return &lv_font_montserrat_40;
}

const lv_font_t *app_assets_font_clock_320(void) {
  return &lv_font_bebas_320;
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

const lv_font_t *app_assets_get_bebas_320(void) {
  return app_assets_font_clock_320();
}

const lv_font_t *app_assets_get_alimama_20(void) {
  return app_assets_font_body_25();
}

static uint32_t utf8_next_codepoint(const char *text, size_t *idx) {
  const uint8_t *s = (const uint8_t *)text;
  uint8_t c = s[*idx];
  if (c == 0) {
    return 0;
  }
  if (c < 0x80) {
    (*idx)++;
    return c;
  }
  if ((c & 0xE0) == 0xC0 && s[*idx + 1]) {
    uint32_t cp = ((uint32_t)(c & 0x1F) << 6) |
                  (uint32_t)(s[*idx + 1] & 0x3F);
    *idx += 2;
    return cp;
  }
  if ((c & 0xF0) == 0xE0 && s[*idx + 1] && s[*idx + 2]) {
    uint32_t cp = ((uint32_t)(c & 0x0F) << 12) |
                  ((uint32_t)(s[*idx + 1] & 0x3F) << 6) |
                  (uint32_t)(s[*idx + 2] & 0x3F);
    *idx += 3;
    return cp;
  }
  if ((c & 0xF8) == 0xF0 && s[*idx + 1] && s[*idx + 2] && s[*idx + 3]) {
    uint32_t cp = ((uint32_t)(c & 0x07) << 18) |
                  ((uint32_t)(s[*idx + 1] & 0x3F) << 12) |
                  ((uint32_t)(s[*idx + 2] & 0x3F) << 6) |
                  (uint32_t)(s[*idx + 3] & 0x3F);
    *idx += 4;
    return cp;
  }
  (*idx)++;
  return c;
}

static void warmup_font_text(const lv_font_t *font, const char *text) {
  if (!font || !text) {
    return;
  }

  size_t idx = 0;
  while (text[idx]) {
    size_t cur = idx;
    uint32_t letter = utf8_next_codepoint(text, &idx);
    size_t next_idx = idx;
    uint32_t next = text[next_idx] ? utf8_next_codepoint(text, &next_idx) : 0;
    if (letter == 0 || letter == '\r' || letter == '\n') {
      continue;
    }

    lv_font_glyph_dsc_t dsc;
    memset(&dsc, 0, sizeof(dsc));
    if (lv_font_get_glyph_dsc(font, &dsc, letter, next)) {
      (void)lv_font_get_glyph_width(font, letter, next);
#if LVGL_VERSION_MAJOR >= 9
      (void)glyph_bitmap_readable(&dsc);
      lv_font_glyph_release_draw_data(&dsc);
#else
      (void)lv_font_get_glyph_bitmap(font, letter);
#endif
    }

    if (idx == cur) {
      idx++;
    }
  }
}

void app_assets_warmup_game_fonts(void) {
  if (!s_init_done) {
    return;
  }

  const int64_t start_us = esp_timer_get_time();
  static const char *game_cn =
      "游戏大厅主页点击进入滑动合并小恐龙跳跃生存打砖块球拍反弹"
      "选择一个游戏菜单新局速度最高生命暂停继续第关发球";
  static const char *game_ascii =
      "ESP32-P4 2048 00000123456789 MENU PAUSE RESUME TAP TO START";

  // 🔥 C 数组字体没有运行时栅格化开销，这里只轻量触达常用字形，保持启动日志一致。
  warmup_font_text(app_assets_font_ui_25(), game_cn);
  warmup_font_text(app_assets_font_title_40(), game_cn);
  warmup_font_text(app_assets_font_number_24(), game_ascii);
  warmup_font_text(app_assets_font_number_40(), game_ascii);

  ESP_LOGI(TAG, "🔥 游戏 C 数组字体预热完成，用时 %lld ms",
           (long long)((esp_timer_get_time() - start_us) / 1000));
}

const lv_image_dsc_t *app_assets_get_image(app_image_id_t id) {
  return app_static_images_get(id);
}
