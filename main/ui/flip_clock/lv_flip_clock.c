// -*- coding: utf-8 -*-
/**
 * @file lv_flip_clock.c
 * @brief LVGL 翻页时钟组件实现
 * @note 翻页节奏与 LVGL9 V31 分支对齐：加速折页、明暗遮罩、动态投影和中缝高光。
 */

#include "lv_flip_clock.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include "esp_log.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "app_assets.h"
#include "weather_service.h"

LV_FONT_DECLARE(lv_font_segoeui_260);
LV_FONT_DECLARE(lv_font_alimama_20);

// ============================================================================
// 🎨 主题配色结构体
// ============================================================================
typedef struct {
    const char * name;
    lv_color_t bg;
    lv_color_t card_top;
    lv_color_t card_bot;
    lv_color_t text;
    lv_color_t colon;
    lv_color_t date;
    lv_color_t highlight;
} clk_theme_t;

static const clk_theme_t s_themes[] = {
    { // 🪨 0: Obsidian Chrome (黑曜金属) - 极简高冷拟物
        .name = "Obsidian Chrome",
        .bg        = LV_COLOR_MAKE(0x0F, 0x0F, 0x11),
        .card_top  = LV_COLOR_MAKE(0x28, 0x2A, 0x2D),
        .card_bot  = LV_COLOR_MAKE(0x1F, 0x21, 0x24),
        .text      = LV_COLOR_MAKE(0xE2, 0xE7, 0xEC),
        .colon     = LV_COLOR_MAKE(0xE2, 0xE7, 0xEC),
        .date      = LV_COLOR_MAKE(0x96, 0x9B, 0xA1),
        .highlight = LV_COLOR_MAKE(0xF5, 0xF7, 0xFA),
    },
    { // 🌊 1: Abyssal Blue (深渊海蓝) - 深海高斯模糊沉浸感
        .name = "Abyssal Blue",
        .bg        = LV_COLOR_MAKE(0x05, 0x10, 0x1C),
        .card_top  = LV_COLOR_MAKE(0x1A, 0x2E, 0x48),
        .card_bot  = LV_COLOR_MAKE(0x12, 0x22, 0x36),
        .text      = LV_COLOR_MAKE(0xFF, 0xD7, 0x82),
        .colon     = LV_COLOR_MAKE(0xFF, 0xA0, 0x40),
        .date      = LV_COLOR_MAKE(0xDF, 0xBE, 0x76),
        .highlight = LV_COLOR_MAKE(0xE0, 0xF2, 0xFE),
    },
    { // 🔥 2: Nixie Tube (辉光管) - 还原苏联 IN-14 真空管温润橘光
        .name = "Nixie Tube",
        .bg        = LV_COLOR_MAKE(0x11, 0x0A, 0x05),
        .card_top  = LV_COLOR_MAKE(0x2C, 0x1A, 0x10),
        .card_bot  = LV_COLOR_MAKE(0x1E, 0x0F, 0x08),
        .text      = LV_COLOR_MAKE(0xFF, 0x66, 0x22),
        .colon     = LV_COLOR_MAKE(0xFF, 0x50, 0x10),
        .date      = LV_COLOR_MAKE(0xE8, 0x8D, 0x42),
        .highlight = LV_COLOR_MAKE(0xFF, 0xB4, 0x55),
    },
    { // 📻 3: Retro VFD (复古荧光) - 80 年代早期录像机青碧色荧光字
        .name = "Retro VFD",
        .bg        = LV_COLOR_MAKE(0x02, 0x0A, 0x0C),
        .card_top  = LV_COLOR_MAKE(0x0C, 0x18, 0x1C),
        .card_bot  = LV_COLOR_MAKE(0x08, 0x10, 0x12),
        .text      = LV_COLOR_MAKE(0x55, 0xFF, 0xE1),
        .colon     = LV_COLOR_MAKE(0x55, 0xFF, 0xE1),
        .date      = LV_COLOR_MAKE(0x46, 0xCC, 0xB4),
        .highlight = LV_COLOR_MAKE(0xAA, 0xFF, 0xF0),
    },
    { // 🌸 4: Sakura Mist (樱花薄雾) - 高级莫兰迪粉灰色系
        .name = "Sakura Mist",
        .bg        = LV_COLOR_MAKE(0x1A, 0x16, 0x18),
        .card_top  = LV_COLOR_MAKE(0x36, 0x2B, 0x2E),
        .card_bot  = LV_COLOR_MAKE(0x28, 0x1F, 0x22),
        .text      = LV_COLOR_MAKE(0xFF, 0xE5, 0xEC),
        .colon     = LV_COLOR_MAKE(0xFF, 0xB6, 0xC1),
        .date      = LV_COLOR_MAKE(0xC9, 0xA9, 0xB2),
        .highlight = LV_COLOR_MAKE(0xFF, 0xFA, 0xFB),
    },
    { // 🌌 5: Aurora Borealis (极光) - 暗夜苍穹下的炫目翠绿极光
        .name = "Aurora Borealis",
        .bg        = LV_COLOR_MAKE(0x06, 0x11, 0x0C),
        .card_top  = LV_COLOR_MAKE(0x17, 0x28, 0x22),
        .card_bot  = LV_COLOR_MAKE(0x0C, 0x16, 0x12),
        .text      = LV_COLOR_MAKE(0x66, 0xFF, 0x99),
        .colon     = LV_COLOR_MAKE(0xAA, 0xFF, 0x66),
        .date      = LV_COLOR_MAKE(0x54, 0xCC, 0xAF),
        .highlight = LV_COLOR_MAKE(0xBC, 0xFF, 0xE0),
    },
    { // 🕹️ 6: Synthwave 80s (合成器波) - 迈阿密之夜，高对比度品红/青/紫
        .name = "Synthwave",
        .bg        = LV_COLOR_MAKE(0x08, 0x07, 0x1A),
        .card_top  = LV_COLOR_MAKE(0x2A, 0x1B, 0x4B),
        .card_bot  = LV_COLOR_MAKE(0x1B, 0x0E, 0x36),
        .text      = LV_COLOR_MAKE(0xFF, 0x53, 0x76),
        .colon     = LV_COLOR_MAKE(0x00, 0xF0, 0xFF),
        .date      = LV_COLOR_MAKE(0x26, 0xDA, 0xFD),
        .highlight = LV_COLOR_MAKE(0xF8, 0x90, 0xFF),
    },
};

#define THEME_COUNT (sizeof(s_themes) / sizeof(s_themes[0]))
static int s_theme_idx = 0;  // 当前主题索引
static void (*s_theme_changed_cb)(void);

void ui_flip_clock_set_theme_changed_cb(void (*cb)(void)) { s_theme_changed_cb = cb; }

// 本工程主题表的字段是按时钟卡片设计的，这里映射成主屏需要的四个语义色：
//   card_bot 是卡片暗面，正好当状态栏这类"表面"；highlight 是强调色；date 是次要文字色。
void ui_flip_clock_get_theme_colors(flip_theme_colors_t *out)
{
    if (!out) return;
    const clk_theme_t *t = &s_themes[s_theme_idx];
    out->bg       = t->bg;
    out->surface2 = t->card_bot;
    out->accent   = t->highlight;
    out->subtext  = t->date;
}

// ============================================================================
// 💾 NVS 配置存储
// ============================================================================
#include "nvs_flash.h"
#include "nvs.h"

#define NVS_NAMESPACE "flip_clock"
#define NVS_KEY_THEME "theme_idx"

static void load_theme_config(void) {
    nvs_handle_t my_handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &my_handle);
    if (err == ESP_OK) {
        int32_t saved_idx = 0;
        err = nvs_get_i32(my_handle, NVS_KEY_THEME, &saved_idx);
        if (err == ESP_OK && saved_idx >= 0 && saved_idx < THEME_COUNT) {
            s_theme_idx = (int)saved_idx;
            ESP_LOGI("FLIP", "💾 已从 NVS 加载主题配置: %s (#%d)", s_themes[s_theme_idx].name, s_theme_idx + 1);
        }
        nvs_close(my_handle);
    }
}

static void save_theme_config(void) {
    nvs_handle_t my_handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &my_handle);
    if (err == ESP_OK) {
        nvs_set_i32(my_handle, NVS_KEY_THEME, (int32_t)s_theme_idx);
        nvs_commit(my_handle);
        nvs_close(my_handle);
        ESP_LOGI("FLIP", "💾 主题配置已保存至 NVS");
    } else {
        ESP_LOGE("FLIP", "❌ 保存主题配置失败: %s", esp_err_to_name(err));
    }
}

// 🛡️ 不随主题变化的固定色
#define CLK_TEXT_SHADOW       lv_color_hex(0x000000)
#define CLK_SPLIT_COLOR       lv_color_hex(0x000000)
#define CLK_SHADOW_COLOR      lv_color_hex(0x000000)

// 📐 尺寸参数
#define DIGIT_W       170
#define DIGIT_H       340
#define CARD_RADIUS   18
#define SPLIT_H       3
#define PAIR_GAP      12
#define GROUP_GAP     14
#define DOT_SIZE      18
#define DOT_GAP       68
#define ANIM_TIME     900
#define TEXT_SHADOW_OFS 3
#define CASCADE_DELAY_MS 60
#define SHADOW_BASE   30
#define SHADOW_PEAK   50

// 🛡️ 静态数字字符串
static const char * const digit_str[] = {
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9"
};
static int32_t s_digit_card_w = DIGIT_W;
static int32_t s_digit_card_h = DIGIT_H;
static int32_t s_digit_text_y_offset = 0;
static int32_t s_colon_gap_runtime = DOT_GAP;
static int32_t s_date_bottom_offset = -10;

static int32_t clamp_i32(int32_t value, int32_t min_value, int32_t max_value) {
    if (value < min_value) {
        return min_value;
    }
    if (value > max_value) {
        return max_value;
    }
    return value;
}

static int32_t get_clock_row_width(void) {
    const int32_t digit_group_w = s_digit_card_w * 2 + PAIR_GAP;
    const int32_t colon_w = DOT_SIZE + 8;
    return digit_group_w * 3 + colon_w * 2 + GROUP_GAP * 5;
}

static void align_top_status_to_clock_cards(lv_obj_t * top_status, int32_t screen_w) {
    if (!top_status) {
        return;
    }

    int32_t status_w = get_clock_row_width();
    if (screen_w > 0) {
        status_w = clamp_i32(status_w, 0, screen_w);
    }

    // 📐 顶部天气状态栏跟随翻页卡片总宽度，左右边缘分别对齐第一张和最后一张卡片。
    lv_obj_set_size(top_status, status_w, 54);
    lv_obj_set_style_pad_left(top_status, 0, 0);
    lv_obj_set_style_pad_right(top_status, 0, 0);
    lv_obj_align(top_status, LV_ALIGN_TOP_MID, 0, 4);
}

static void update_clock_layout_metrics(const lv_font_t * font, int32_t screen_w, int32_t screen_h) {
    LV_UNUSED(screen_w);
    int32_t line_height = font ? lv_font_get_line_height(font) : 300;

    // 📐 对齐 LVGL9.4 翻页时钟范例：卡片和冒号使用固定像素尺寸，
    // 不根据当前屏高压缩，否则 LVGL8 视觉尺寸会比参考分支更矮。
    s_digit_card_w = DIGIT_W;
    s_digit_card_h = clamp_i32(DIGIT_H, 300, screen_h > 120 ? screen_h - 120 : DIGIT_H);
    s_digit_text_y_offset = -((s_digit_card_h - line_height) / 12);
    s_colon_gap_runtime = DOT_GAP;
    s_date_bottom_offset = -18;
}

static void anim_opa_cb(void * var, int32_t v);

static int32_t anim_path_ease_in_cubic(const lv_anim_t * a) {
#if LVGL_VERSION_MAJOR == 8
    int32_t duration = a->time;
#else
    int32_t duration = a->duration;
#endif
    int32_t t = lv_map(a->act_time, 0, duration, 0, 1024);
    int64_t step = ((int64_t)t * t * t) >> 20;
    return lv_map((int32_t)step, 0, 1024, a->start_value, a->end_value);
}

static void set_label_pair_val(lv_obj_t * lbl, lv_obj_t * shadow_lbl, int val) {
    if (val < 0 || val > 9) return;
    lv_label_set_text_static(lbl, digit_str[val]);
    if (shadow_lbl) lv_label_set_text_static(shadow_lbl, digit_str[val]);
}

// ============================================================================
// 🎬 动画回调
// ============================================================================

#if LVGL_VERSION_MAJOR == 8
#define FLIP_FLAP_CANVAS_CF LV_IMG_CF_TRUE_COLOR

static size_t lvgl8_flap_buf_size(int32_t w, int32_t h) {
    return (size_t)w * (size_t)h * sizeof(lv_color_t);
}

static void * flip_flap_malloc(size_t size) {
    void * ptr = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ptr) {
        ptr = heap_caps_malloc(size, MALLOC_CAP_8BIT);
    }
    return ptr;
}

static bool lvgl8_flap_bitmaps_ready(const lv_flip_digit_t * d) {
    return d && d->top_flap_canvas && d->bot_flap_canvas &&
           d->top_flap_src_buf && d->bot_flap_src_buf &&
           d->top_flap_frame_buf && d->bot_flap_frame_buf &&
           d->flap_full_src_buf &&
           d->flap_w > 0 && d->flap_half_h > 0 && d->flap_font;
}

static void set_overlay_height(lv_obj_t * overlay, int32_t h) {
    if (!overlay) return;
    lv_obj_set_height(overlay, h);
    lv_obj_align(overlay, LV_ALIGN_CENTER, 0, 0);
}

static void set_legacy_flap_overlay_height(lv_obj_t * flap, int32_t h) {
    if (!flap || lv_obj_get_child_cnt(flap) < 2) return;
    set_overlay_height(lv_obj_get_child(flap, 1), h);
}

static void set_legacy_top_flap_height(lv_obj_t * flap, int32_t h) {
    if (!flap) return;
    lv_obj_t * parent = lv_obj_get_parent(flap);
    if (!parent) return;

    const int32_t half_h = lv_obj_get_height(parent) / 2;
    h = clamp_i32(h, 1, half_h);

    lv_obj_set_height(flap, h);
    lv_obj_set_y(flap, half_h - h);

    lv_obj_t * wrap = lv_obj_get_child(flap, 0);
    if (wrap) {
        lv_obj_set_y(wrap, -(half_h - h));
    }
    set_legacy_flap_overlay_height(flap, h);
}

static void set_legacy_bot_flap_height(lv_obj_t * flap, int32_t h) {
    if (!flap) return;
    lv_obj_t * parent = lv_obj_get_parent(flap);
    if (!parent) return;

    const int32_t half_h = lv_obj_get_height(parent) / 2;
    h = clamp_i32(h, 1, half_h);

    lv_obj_set_height(flap, h);
    lv_obj_set_y(flap, half_h);

    lv_obj_t * wrap = lv_obj_get_child(flap, 0);
    if (wrap) {
        lv_obj_set_y(wrap, -half_h);
    }
    set_legacy_flap_overlay_height(flap, h);
}

static void scale_lvgl8_half_frame(const uint8_t * src, uint8_t * dst,
                                   int32_t w, int32_t half_h, int32_t out_h,
                                   bool is_top) {
    const size_t row_bytes = (size_t)w * sizeof(lv_color_t);

    if (out_h >= half_h) {
        memcpy(dst, src, row_bytes * (size_t)half_h);
        return;
    }

    for (int32_t y = 0; y < out_h; y++) {
        int32_t src_y;
        if (out_h <= 1) {
            src_y = is_top ? (half_h - 1) : 0;
        } else {
            src_y = (int32_t)(((int64_t)y * (half_h - 1)) / (out_h - 1));
        }
        memcpy(dst + (size_t)y * row_bytes,
               src + (size_t)src_y * row_bytes,
               row_bytes);
    }
}

static void render_lvgl8_half_source(lv_flip_digit_t * d, bool is_top, int val) {
    if (!lvgl8_flap_bitmaps_ready(d) || val < 0 || val > 9) return;

    lv_obj_t * canvas = is_top ? d->top_flap_canvas : d->bot_flap_canvas;
    uint8_t * src = is_top ? d->top_flap_src_buf : d->bot_flap_src_buf;
    uint8_t * frame = is_top ? d->top_flap_frame_buf : d->bot_flap_frame_buf;
    const int32_t w = d->flap_w;
    const int32_t half_h = d->flap_half_h;
    const int32_t full_h = half_h * 2;
    const size_t row_bytes = (size_t)w * sizeof(lv_color_t);
    const lv_color_t card_color = is_top ? s_themes[s_theme_idx].card_top
                                         : s_themes[s_theme_idx].card_bot;

    // LVGL8 没有独立 Y 缩放。先按完整卡片高度渲染数字，再裁切出上下半页，
    // 避免在半高 canvas 内使用负坐标裁剪导致字形位置和 LVGL9 分支不一致。
    lv_canvas_set_buffer(canvas, d->flap_full_src_buf, w, full_h, FLIP_FLAP_CANVAS_CF);
    lv_obj_set_size(canvas, w, full_h);
    lv_canvas_fill_bg(canvas, card_color, LV_OPA_COVER);

    const int32_t line_h = lv_font_get_line_height(d->flap_font);
    const int32_t full_text_y = ((full_h - line_h) / 2) + s_digit_text_y_offset;

    lv_draw_label_dsc_t label_dsc;
    lv_draw_label_dsc_init(&label_dsc);
    label_dsc.font = d->flap_font;
    label_dsc.align = LV_TEXT_ALIGN_CENTER;
    label_dsc.color = CLK_TEXT_SHADOW;
    label_dsc.opa = LV_OPA_70;
    lv_canvas_draw_text(canvas, 0, full_text_y + TEXT_SHADOW_OFS, w, &label_dsc,
                        digit_str[val]);

    label_dsc.color = s_themes[s_theme_idx].text;
    label_dsc.opa = LV_OPA_COVER;
    lv_canvas_draw_text(canvas, 0, full_text_y, w, &label_dsc, digit_str[val]);

    const uint8_t * half_src = d->flap_full_src_buf + (is_top ? 0 : (size_t)half_h * row_bytes);
    memcpy(src, half_src, row_bytes * (size_t)half_h);

    lv_canvas_set_buffer(canvas, frame, w, half_h, FLIP_FLAP_CANVAS_CF);
    lv_obj_set_size(canvas, w, half_h);
    lv_obj_align(canvas, LV_ALIGN_TOP_MID, 0, 0);
}

static void set_lvgl8_flap_height(lv_flip_digit_t * d, bool is_top, int32_t h) {
    if (!d || !d->cont) return;

    const int32_t half_h = lv_obj_get_height(d->cont) / 2;
    h = clamp_i32(h, 1, half_h);

    lv_obj_t * flap = is_top ? d->top_flap : d->bot_flap;
    if (!flap) return;

    if (lvgl8_flap_bitmaps_ready(d)) {
        uint8_t * src = is_top ? d->top_flap_src_buf : d->bot_flap_src_buf;
        uint8_t * frame = is_top ? d->top_flap_frame_buf : d->bot_flap_frame_buf;
        lv_obj_t * canvas = is_top ? d->top_flap_canvas : d->bot_flap_canvas;

        scale_lvgl8_half_frame(src, frame, d->flap_w, d->flap_half_h, h, is_top);
        lv_obj_set_height(flap, h);
        lv_obj_set_y(flap, is_top ? (half_h - h) : half_h);
        lv_obj_set_size(canvas, d->flap_w, h);
        lv_obj_align(canvas, LV_ALIGN_TOP_MID, 0, 0);
        set_overlay_height(is_top ? d->top_flap_overlay : d->bot_flap_overlay, h);
        lv_obj_invalidate(canvas);
        return;
    }

    if (is_top) {
        set_legacy_top_flap_height(flap, h);
    } else {
        set_legacy_bot_flap_height(flap, h);
    }
}

static void reset_flap_geometry(lv_flip_digit_t * digit) {
    if (!digit || !digit->cont) return;
    const int32_t half_h = lv_obj_get_height(digit->cont) / 2;
    set_lvgl8_flap_height(digit, true, half_h);
    set_lvgl8_flap_height(digit, false, half_h);
}

static void refresh_lvgl8_flap_sources(lv_flip_digit_t * digit) {
    if (!digit || !lvgl8_flap_bitmaps_ready(digit)) return;
    render_lvgl8_half_source(digit, true, digit->current_val);
    render_lvgl8_half_source(digit, false, digit->current_val);
    reset_flap_geometry(digit);
}

static void anim_top_height_cb(void * var, int32_t v) {
    set_lvgl8_flap_height((lv_flip_digit_t *)var, true, v);
}

static void anim_bot_height_cb(void * var, int32_t v) {
    set_lvgl8_flap_height((lv_flip_digit_t *)var, false, v);
}

static void free_lvgl8_flap_bitmaps(lv_flip_digit_t * d);

static bool init_lvgl8_flap_bitmaps(lv_flip_digit_t * d, int32_t width,
                                    int32_t half_h, const lv_font_t * font) {
    if (!d || width <= 0 || half_h <= 0 || !font) return false;

    const size_t buf_size = lvgl8_flap_buf_size(width, half_h);
    const size_t full_buf_size = lvgl8_flap_buf_size(width, half_h * 2);
    d->top_flap_src_buf = (uint8_t *)flip_flap_malloc(buf_size);
    d->bot_flap_src_buf = (uint8_t *)flip_flap_malloc(buf_size);
    d->top_flap_frame_buf = (uint8_t *)flip_flap_malloc(buf_size);
    d->bot_flap_frame_buf = (uint8_t *)flip_flap_malloc(buf_size);
    d->flap_full_src_buf = (uint8_t *)flip_flap_malloc(full_buf_size);
    if (!d->top_flap_src_buf || !d->bot_flap_src_buf ||
        !d->top_flap_frame_buf || !d->bot_flap_frame_buf ||
        !d->flap_full_src_buf) {
        ESP_LOGE("FLIP", "❌ LVGL8 翻片位图缓冲分配失败: half=%u full=%u bytes",
                 (unsigned)buf_size, (unsigned)full_buf_size);
        free_lvgl8_flap_bitmaps(d);
        return false;
    }

    d->flap_w = width;
    d->flap_half_h = half_h;
    d->flap_font = font;

    d->top_flap_canvas = lv_canvas_create(d->top_flap);
    d->bot_flap_canvas = lv_canvas_create(d->bot_flap);
    if (!d->top_flap_canvas || !d->bot_flap_canvas) {
        ESP_LOGE("FLIP", "❌ LVGL8 翻片 Canvas 创建失败");
        free_lvgl8_flap_bitmaps(d);
        return false;
    }

    lv_canvas_set_buffer(d->top_flap_canvas, d->top_flap_frame_buf, width,
                         half_h, FLIP_FLAP_CANVAS_CF);
    lv_canvas_set_buffer(d->bot_flap_canvas, d->bot_flap_frame_buf, width,
                         half_h, FLIP_FLAP_CANVAS_CF);
    lv_obj_set_size(d->top_flap_canvas, width, half_h);
    lv_obj_set_size(d->bot_flap_canvas, width, half_h);
    lv_obj_remove_flag(d->top_flap_canvas, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(d->bot_flap_canvas, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(d->top_flap_canvas, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_align(d->bot_flap_canvas, LV_ALIGN_TOP_MID, 0, 0);

    lv_obj_t * top_wrap = lv_obj_get_child_cnt(d->top_flap) > 0 ? lv_obj_get_child(d->top_flap, 0) : NULL;
    lv_obj_t * bot_wrap = lv_obj_get_child_cnt(d->bot_flap) > 0 ? lv_obj_get_child(d->bot_flap, 0) : NULL;
    if (top_wrap) lv_obj_add_flag(top_wrap, LV_OBJ_FLAG_HIDDEN);
    if (bot_wrap) lv_obj_add_flag(bot_wrap, LV_OBJ_FLAG_HIDDEN);
    if (d->top_flap_overlay) lv_obj_move_foreground(d->top_flap_overlay);
    if (d->bot_flap_overlay) lv_obj_move_foreground(d->bot_flap_overlay);

    render_lvgl8_half_source(d, true, d->current_val);
    render_lvgl8_half_source(d, false, d->current_val);
    reset_flap_geometry(d);
    return true;
}

static void free_lvgl8_flap_bitmaps(lv_flip_digit_t * d) {
    if (!d) return;
    if (d->top_flap_canvas) {
        lv_obj_delete(d->top_flap_canvas);
    }
    if (d->bot_flap_canvas) {
        lv_obj_delete(d->bot_flap_canvas);
    }
    free(d->top_flap_src_buf);
    free(d->bot_flap_src_buf);
    free(d->top_flap_frame_buf);
    free(d->bot_flap_frame_buf);
    free(d->flap_full_src_buf);
    d->top_flap_src_buf = NULL;
    d->bot_flap_src_buf = NULL;
    d->top_flap_frame_buf = NULL;
    d->bot_flap_frame_buf = NULL;
    d->flap_full_src_buf = NULL;
    d->top_flap_canvas = NULL;
    d->bot_flap_canvas = NULL;
    d->flap_w = 0;
    d->flap_half_h = 0;
    d->flap_font = NULL;
}
#else
static void anim_scale_y_cb(void * var, int32_t v) {
    lv_obj_set_style_transform_scale_y((lv_obj_t *)var, v, 0);
}
#endif

// 🎬 通用透明度动画回调
static void anim_opa_cb(void * var, int32_t v) {
    lv_obj_set_style_bg_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

// 🔦 阴影宽度动画回调
static void anim_shadow_width_cb(void * var, int32_t v) {
    lv_obj_set_style_shadow_width((lv_obj_t *)var, v, 0);
}

// ============================================================================
// 🎬 翻转动画完成/启动回调
// ============================================================================

// 🎬 V31: 下半页动画完成 — 恢复所有静态状态
static void anim_bot_ready_cb(lv_anim_t * a_b) {
    lv_flip_digit_t * d = (lv_flip_digit_t *)a_b->user_data;

    set_label_pair_val(d->top_bg_lbl, d->top_bg_shadow_lbl, d->current_val);
    set_label_pair_val(d->bot_bg_lbl, d->bot_bg_shadow_lbl, d->current_val);

    lv_obj_add_flag(d->top_flap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(d->bot_flap, LV_OBJ_FLAG_HIDDEN);

#if LVGL_VERSION_MAJOR == 8
    refresh_lvgl8_flap_sources(d);
#else
    // 🛡️ 移除 scale_y 属性，释放 layer 渲染缓冲区
    lv_obj_remove_local_style_prop(d->top_flap, LV_STYLE_TRANSFORM_SCALE_Y, 0);
    lv_obj_remove_local_style_prop(d->bot_flap, LV_STYLE_TRANSFORM_SCALE_Y, 0);
#endif

    // 🛡️ V31: 还原附加特效属性
    lv_obj_set_style_bg_opa(d->top_flap_overlay, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(d->bot_flap_overlay, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(d->split_highlight, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(d->cont, SHADOW_BASE, 0);

    d->animating = false;
    d->a_bot_ptr = NULL;
}

// 🎬 上半页动画完成 — 清理
static void anim_top_ready_cb(lv_anim_t * a) {
    lv_flip_digit_t * digit = (lv_flip_digit_t *)a->user_data;
    digit->a_top_ptr = NULL;

    lv_obj_add_flag(digit->top_flap, LV_OBJ_FLAG_HIDDEN);
#if LVGL_VERSION_MAJOR == 8
    set_lvgl8_flap_height(digit, true, lv_obj_get_height(digit->cont) / 2);
#else
    lv_obj_remove_local_style_prop(digit->top_flap, LV_STYLE_TRANSFORM_SCALE_Y, 0);
#endif
    lv_obj_set_style_bg_opa(digit->top_flap_overlay, LV_OPA_TRANSP, 0);
}

// 🎬 下半页动画启动回调 — delay 到期时准备托底
static void anim_bot_start_cb(lv_anim_t * a) {
    lv_flip_digit_t * digit = (lv_flip_digit_t *)a->user_data;

    set_label_pair_val(digit->bot_bg_lbl, digit->bot_bg_shadow_lbl, digit->current_val);
    lv_obj_remove_flag(digit->bot_flap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(digit->bot_flap);
    lv_obj_move_foreground(digit->split_highlight);
}

// ============================================================================
// 🧱 半页卡片创建
// ============================================================================

static lv_obj_t * create_half_flap(lv_obj_t * parent, int32_t w, int32_t h, bool is_top) {
    lv_obj_t * cont = lv_obj_create(parent);
    lv_obj_set_size(cont, w, h);
    lv_obj_remove_flag(cont, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(cont, is_top ? s_themes[s_theme_idx].card_top : s_themes[s_theme_idx].card_bot, 0);
    lv_obj_set_style_bg_opa(cont, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cont, 0, 0);
    lv_obj_set_style_radius(cont, 0, 0);
    lv_obj_set_style_pad_all(cont, 0, 0);
    return cont;
}

// ============================================================================
// 🔤 半页内文字标签 (主体 + 阴影)
// ============================================================================

static void create_label_in_flap(lv_obj_t * flap, int32_t w, int32_t full_h,
                                  const lv_font_t * font, bool is_top,
                                  lv_obj_t ** out_lbl, lv_obj_t ** out_shadow) {
    lv_obj_t * wrap = lv_obj_create(flap);
    lv_obj_set_size(wrap, w, full_h);
    lv_obj_set_style_bg_opa(wrap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(wrap, 0, 0);
    lv_obj_set_style_pad_all(wrap, 0, 0);
    lv_obj_remove_flag(wrap, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    if (is_top) {
        lv_obj_align(wrap, LV_ALIGN_TOP_MID, 0, 0);
    } else {
        lv_obj_align(wrap, LV_ALIGN_BOTTOM_MID, 0, 0);
    }

    lv_obj_t * shadow_lbl = lv_label_create(wrap);
    lv_obj_set_style_text_font(shadow_lbl, font, 0);
    lv_obj_set_style_text_color(shadow_lbl, CLK_TEXT_SHADOW, 0);
    lv_obj_set_style_text_opa(shadow_lbl, LV_OPA_70, 0);
    lv_label_set_text(shadow_lbl, "0");
    lv_obj_align(shadow_lbl, LV_ALIGN_CENTER, 0, s_digit_text_y_offset + TEXT_SHADOW_OFS);
    *out_shadow = shadow_lbl;

    lv_obj_t * lbl = lv_label_create(wrap);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, s_themes[s_theme_idx].text, 0);
    lv_label_set_text(lbl, "0");
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, s_digit_text_y_offset);
    *out_lbl = lbl;
}

// 🎬 V31: 在翻片上创建黑色渐暗遮罩层
static lv_obj_t * create_flap_overlay(lv_obj_t * flap, int32_t w, int32_t h) {
    lv_obj_t * ov = lv_obj_create(flap);
    lv_obj_set_size(ov, w, h);
    lv_obj_set_style_bg_color(ov, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(ov, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ov, 0, 0);
    lv_obj_set_style_radius(ov, 0, 0);
    lv_obj_set_style_pad_all(ov, 0, 0);
    lv_obj_remove_flag(ov, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(ov, LV_ALIGN_CENTER, 0, 0);
    return ov;
}

// ============================================================================
// 💎 完整数字卡片 (V31: 新增遮罩与高光)
// ============================================================================

lv_flip_digit_t * lv_flip_digit_create(lv_obj_t * parent, int32_t width,
                                        int32_t height, const lv_font_t * font) {
    lv_flip_digit_t * d = (lv_flip_digit_t *)malloc(sizeof(lv_flip_digit_t));
    if (!d) return NULL;

    d->current_val = 0;
    d->anim_time_ms = ANIM_TIME;
    d->animating = false;
    d->a_top_ptr = NULL;
    d->a_bot_ptr = NULL;
    d->pending_timer = NULL;
    d->pending_target_val = 0;
    d->pending_anim_ms = 0;
#if LVGL_VERSION_MAJOR == 8
    d->top_flap_canvas = NULL;
    d->bot_flap_canvas = NULL;
    d->top_flap_src_buf = NULL;
    d->bot_flap_src_buf = NULL;
    d->top_flap_frame_buf = NULL;
    d->bot_flap_frame_buf = NULL;
    d->flap_full_src_buf = NULL;
    d->flap_w = 0;
    d->flap_half_h = 0;
    d->flap_font = NULL;
#endif

    // 📦 外层容器 (圆角裁剪 + 阴影)
    d->cont = lv_obj_create(parent);
    lv_obj_set_size(d->cont, width, height);
    lv_obj_remove_flag(d->cont, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(d->cont, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(d->cont, 0, 0);
    lv_obj_set_style_pad_all(d->cont, 0, 0);
    lv_obj_set_style_radius(d->cont, CARD_RADIUS, 0);
    lv_obj_set_style_clip_corner(d->cont, true, 0);

    lv_obj_set_style_shadow_color(d->cont, CLK_SHADOW_COLOR, 0);
    lv_obj_set_style_shadow_width(d->cont, SHADOW_BASE, 0);
    lv_obj_set_style_shadow_spread(d->cont, 2, 0);
    lv_obj_set_style_shadow_opa(d->cont, LV_OPA_70, 0);
    lv_obj_set_style_shadow_offset_y(d->cont, 3, 0);

    int32_t half_h = height / 2;

    // 1. 静态下半页
    d->bot_bg = create_half_flap(d->cont, width, half_h, false);
    lv_obj_align(d->bot_bg, LV_ALIGN_BOTTOM_MID, 0, 0);
    create_label_in_flap(d->bot_bg, width, height, font, false,
                         &d->bot_bg_lbl, &d->bot_bg_shadow_lbl);

    // 2. 静态上半页
    d->top_bg = create_half_flap(d->cont, width, half_h, true);
    lv_obj_align(d->top_bg, LV_ALIGN_TOP_MID, 0, 0);
    create_label_in_flap(d->top_bg, width, height, font, true,
                         &d->top_bg_lbl, &d->top_bg_shadow_lbl);

    // 3. 中缝分割线
    lv_obj_t * split = lv_obj_create(d->cont);
    lv_obj_set_size(split, width, SPLIT_H);
    lv_obj_set_style_bg_color(split, CLK_SPLIT_COLOR, 0);
    lv_obj_set_style_bg_opa(split, (lv_opa_t)102, 0);
    lv_obj_set_style_border_width(split, 0, 0);
    lv_obj_remove_flag(split, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_radius(split, 0, 0);
    lv_obj_align(split, LV_ALIGN_CENTER, 0, 0);

    // ✨ V31: 中缝高光线 (翻转过渡瞬间闪烁)
    d->split_highlight = lv_obj_create(d->cont);
    lv_obj_set_size(d->split_highlight, width, 2);
    lv_obj_set_style_bg_color(d->split_highlight, s_themes[s_theme_idx].highlight, 0);
    lv_obj_set_style_bg_opa(d->split_highlight, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(d->split_highlight, 0, 0);
    lv_obj_set_style_radius(d->split_highlight, 0, 0);
    lv_obj_remove_flag(d->split_highlight, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(d->split_highlight, LV_ALIGN_CENTER, 0, 0);

    // 4. 翻转下半页 (初始隐藏)
    d->bot_flap = create_half_flap(d->cont, width, half_h, false);
    lv_obj_align(d->bot_flap, LV_ALIGN_BOTTOM_MID, 0, 0);
    create_label_in_flap(d->bot_flap, width, height, font, false,
                         &d->bot_flap_lbl, &d->bot_flap_shadow_lbl);
    d->bot_flap_overlay = create_flap_overlay(d->bot_flap, width, half_h);
    lv_obj_add_flag(d->bot_flap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_transform_pivot_x(d->bot_flap, width / 2, 0);
    lv_obj_set_style_transform_pivot_y(d->bot_flap, 0, 0);

    // 5. 翻转上半页 (初始隐藏)
    d->top_flap = create_half_flap(d->cont, width, half_h, true);
    lv_obj_align(d->top_flap, LV_ALIGN_TOP_MID, 0, 0);
    create_label_in_flap(d->top_flap, width, height, font, true,
                         &d->top_flap_lbl, &d->top_flap_shadow_lbl);
    d->top_flap_overlay = create_flap_overlay(d->top_flap, width, half_h);
    lv_obj_add_flag(d->top_flap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_transform_pivot_x(d->top_flap, width / 2, 0);
    lv_obj_set_style_transform_pivot_y(d->top_flap, half_h, 0);

#if LVGL_VERSION_MAJOR == 8
    if (!init_lvgl8_flap_bitmaps(d, width, half_h, font)) {
        ESP_LOGW("FLIP", "⚠️ LVGL8 翻片位图模式不可用，回退到裁剪动画");
    }
#endif

    return d;
}

// ============================================================================
// 🔧 翻页逻辑
// ============================================================================

// 🛡️ V31: 清理所有附加动画和属性
static void cleanup_v31_effects(lv_flip_digit_t * digit) {
    if (!digit) return;
    lv_anim_delete(digit->cont, anim_shadow_width_cb);
    if (digit->top_flap_overlay) lv_anim_delete(digit->top_flap_overlay, NULL);
    if (digit->bot_flap_overlay) lv_anim_delete(digit->bot_flap_overlay, NULL);
    if (digit->split_highlight) lv_anim_delete(digit->split_highlight, NULL);
    lv_obj_set_style_shadow_width(digit->cont, SHADOW_BASE, 0);
    if (digit->top_flap_overlay) {
        lv_obj_set_style_bg_opa(digit->top_flap_overlay, LV_OPA_TRANSP, 0);
    }
    if (digit->bot_flap_overlay) {
        lv_obj_set_style_bg_opa(digit->bot_flap_overlay, LV_OPA_TRANSP, 0);
    }
    if (digit->split_highlight) {
        lv_obj_set_style_bg_opa(digit->split_highlight, LV_OPA_TRANSP, 0);
    }
}

static void stop_digit_runtime(lv_flip_digit_t * digit) {
    if (!digit) return;
    if (digit->pending_timer) {
        lv_timer_delete(digit->pending_timer);
        digit->pending_timer = NULL;
    }
    if (digit->a_top_ptr) {
#if LVGL_VERSION_MAJOR == 8
        lv_anim_delete(digit, anim_top_height_cb);
#else
        lv_anim_delete(digit->top_flap, NULL);
#endif
        digit->a_top_ptr = NULL;
    }
    if (digit->a_bot_ptr) {
#if LVGL_VERSION_MAJOR == 8
        lv_anim_delete(digit, anim_bot_height_cb);
#else
        lv_anim_delete(digit->bot_flap, NULL);
#endif
        digit->a_bot_ptr = NULL;
    }
    cleanup_v31_effects(digit);
    lv_obj_add_flag(digit->top_flap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(digit->bot_flap, LV_OBJ_FLAG_HIDDEN);
    set_label_pair_val(digit->top_bg_lbl, digit->top_bg_shadow_lbl, digit->current_val);
    set_label_pair_val(digit->bot_bg_lbl, digit->bot_bg_shadow_lbl, digit->current_val);
#if LVGL_VERSION_MAJOR == 8
    refresh_lvgl8_flap_sources(digit);
#else
    lv_obj_remove_local_style_prop(digit->top_flap, LV_STYLE_TRANSFORM_SCALE_Y, 0);
    lv_obj_remove_local_style_prop(digit->bot_flap, LV_STYLE_TRANSFORM_SCALE_Y, 0);
#endif
    digit->animating = false;
}

static void delayed_flip_cb(lv_timer_t * timer) {
    lv_flip_digit_t * digit = (lv_flip_digit_t *)lv_timer_get_user_data(timer);
    int val = digit ? digit->pending_target_val : -1;

    // 🛡️ Bug Fix: 定时器已触发，清除 digit 中的追踪指针
    if (digit) digit->pending_timer = NULL;

    if (!digit || val < 0 || val > 9 || digit->current_val == val) return;

    // 🛡️ 如果上一次动画还在跑，强制终止并恢复干净状态
    if (digit->animating) {
        stop_digit_runtime(digit);
    }

    // 背景层: 上半页显示新值 (露出), 下半页显示旧值 (托底)
    set_label_pair_val(digit->top_bg_lbl, digit->top_bg_shadow_lbl, val);
    set_label_pair_val(digit->bot_bg_lbl, digit->bot_bg_shadow_lbl, digit->current_val);

    // 翻转上半页 (显示旧值, 从满高翻到 0)
    set_label_pair_val(digit->top_flap_lbl, digit->top_flap_shadow_lbl, digit->current_val);
    lv_obj_remove_flag(digit->top_flap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(digit->top_flap);
#if LVGL_VERSION_MAJOR == 8
    const int32_t half_h_px = lv_obj_get_height(digit->cont) / 2;
    render_lvgl8_half_source(digit, true, digit->current_val);
    set_lvgl8_flap_height(digit, true, half_h_px);
#else
    lv_obj_set_style_transform_scale_y(digit->top_flap, 256, 0);
#endif

    // 翻转下半页 (显示新值, 从 1 翻到满高, 初始隐藏)
    set_label_pair_val(digit->bot_flap_lbl, digit->bot_flap_shadow_lbl, val);
    lv_obj_add_flag(digit->bot_flap, LV_OBJ_FLAG_HIDDEN);
#if LVGL_VERSION_MAJOR == 8
    render_lvgl8_half_source(digit, false, val);
    set_lvgl8_flap_height(digit, false, 1);
#else
    lv_obj_set_style_transform_scale_y(digit->bot_flap, 1, 0);
#endif

    digit->current_val = val;
    digit->animating = true;

    uint32_t anim_time = digit->pending_anim_ms ? digit->pending_anim_ms : digit->anim_time_ms;
    if (anim_time < 120) {
        anim_time = 120;
    }
    digit->pending_anim_ms = 0;
    uint32_t half_t = anim_time / 2;

    // ═══════════════════════════════════════════════════════════
    // 🎬 上半页压缩动画 (256→1)
    // ═══════════════════════════════════════════════════════════
    lv_anim_t a_top;
    lv_anim_init(&a_top);
#if LVGL_VERSION_MAJOR == 8
    lv_anim_set_var(&a_top, digit);
    lv_anim_set_values(&a_top, half_h_px, 1);
    lv_anim_set_exec_cb(&a_top, anim_top_height_cb);
#else
    lv_anim_set_var(&a_top, digit->top_flap);
    lv_anim_set_values(&a_top, 256, 1);
    lv_anim_set_exec_cb(&a_top, anim_scale_y_cb);
#endif
    lv_anim_set_duration(&a_top, half_t);
    lv_anim_set_completed_cb(&a_top, anim_top_ready_cb);
    lv_anim_set_user_data(&a_top, digit);
    lv_anim_set_path_cb(&a_top, anim_path_ease_in_cubic);
    digit->a_top_ptr = lv_anim_start(&a_top);

    // 🎬 #1+#5: 上半页渐暗遮罩 (翻面远离光源)
    lv_anim_t a_top_ov;
    lv_anim_init(&a_top_ov);
    lv_anim_set_var(&a_top_ov, digit->top_flap_overlay);
    lv_anim_set_values(&a_top_ov, LV_OPA_TRANSP, LV_OPA_70);
    lv_anim_set_duration(&a_top_ov, half_t);
    lv_anim_set_exec_cb(&a_top_ov, anim_opa_cb);
    lv_anim_set_path_cb(&a_top_ov, lv_anim_path_ease_in);
    lv_anim_start(&a_top_ov);

    // ═══════════════════════════════════════════════════════════
    // 🎬 下半页展开动画 (1→256)
    // ═══════════════════════════════════════════════════════════
    lv_anim_t a_bot;
    lv_anim_init(&a_bot);
#if LVGL_VERSION_MAJOR == 8
    lv_anim_set_var(&a_bot, digit);
    lv_anim_set_values(&a_bot, 1, half_h_px);
    lv_anim_set_exec_cb(&a_bot, anim_bot_height_cb);
#else
    lv_anim_set_var(&a_bot, digit->bot_flap);
    lv_anim_set_values(&a_bot, 1, 256);
    lv_anim_set_exec_cb(&a_bot, anim_scale_y_cb);
#endif
    lv_anim_set_duration(&a_bot, half_t);
    lv_anim_set_delay(&a_bot, half_t);
    lv_anim_set_start_cb(&a_bot, anim_bot_start_cb);
    lv_anim_set_completed_cb(&a_bot, anim_bot_ready_cb);
    lv_anim_set_user_data(&a_bot, digit);
    lv_anim_set_path_cb(&a_bot, lv_anim_path_overshoot);
    digit->a_bot_ptr = lv_anim_start(&a_bot);

    // 🎬 #1: 下半页亮化遮罩 (展开时逐渐受光)
    lv_anim_t a_bot_ov;
    lv_anim_init(&a_bot_ov);
    lv_anim_set_var(&a_bot_ov, digit->bot_flap_overlay);
    lv_anim_set_values(&a_bot_ov, LV_OPA_70, LV_OPA_TRANSP);
    lv_anim_set_duration(&a_bot_ov, half_t);
    lv_anim_set_delay(&a_bot_ov, half_t);
    lv_anim_set_exec_cb(&a_bot_ov, anim_opa_cb);
    lv_anim_set_path_cb(&a_bot_ov, lv_anim_path_ease_out);
    lv_anim_start(&a_bot_ov);

    // ═══════════════════════════════════════════════════════════
    // 🔦 #3: 卡片投影呼吸 (翻转中扩大，落地后收小)
    // ═══════════════════════════════════════════════════════════
    lv_anim_t a_shadow;
    lv_anim_init(&a_shadow);
    lv_anim_set_var(&a_shadow, digit->cont);
    lv_anim_set_values(&a_shadow, SHADOW_BASE, SHADOW_PEAK);
    lv_anim_set_duration(&a_shadow, half_t);
    lv_anim_set_playback_duration(&a_shadow, half_t);
    lv_anim_set_exec_cb(&a_shadow, anim_shadow_width_cb);
    lv_anim_set_path_cb(&a_shadow, lv_anim_path_ease_in_out);
    lv_anim_start(&a_shadow);

    // ═══════════════════════════════════════════════════════════
    // ✨ #4: 中缝高光闪烁 (过渡瞬间一闪)
    // ═══════════════════════════════════════════════════════════
    lv_anim_t a_hl;
    lv_anim_init(&a_hl);
    lv_anim_set_var(&a_hl, digit->split_highlight);
    lv_anim_set_values(&a_hl, LV_OPA_TRANSP, LV_OPA_50);
    lv_anim_set_duration(&a_hl, 80);
    lv_anim_set_delay(&a_hl, half_t > 40 ? half_t - 40 : 0);
    lv_anim_set_playback_duration(&a_hl, 80);
    lv_anim_set_exec_cb(&a_hl, anim_opa_cb);
    lv_anim_start(&a_hl);
}

void lv_flip_digit_set_val_anim(lv_flip_digit_t * digit, int val, uint32_t delay_ms,
                                uint16_t anim_ms) {
    if (!digit || val < 0 || val > 9 || digit->current_val == val) return;

    // 🛡️ Bug Fix: 若上一个延迟定时器还未触发，先取消它再创建新的
    if (digit->pending_timer) {
        lv_timer_delete(digit->pending_timer);
        digit->pending_timer = NULL;
    }

    digit->pending_target_val = val;
    digit->pending_anim_ms = anim_ms;

    lv_timer_t * t = lv_timer_create(delayed_flip_cb, (delay_ms > 0) ? delay_ms : 1, digit);
    lv_timer_set_repeat_count(t, 1);
    digit->pending_timer = t;  // 🛡️ 追踪定时器，供 cleanup 时取消
}

void lv_flip_digit_set_val(lv_flip_digit_t * digit, int val, uint32_t delay_ms) {
    lv_flip_digit_set_val_anim(digit, val, delay_ms, 0);
}

// ============================================================================
// ⚡ 无动画跳转 (首次时间同步)
// ============================================================================

void lv_flip_digit_set_val_no_anim(lv_flip_digit_t * digit, int val) {
    if (!digit || val < 0 || val > 9) return;

    stop_digit_runtime(digit);
    if (digit->current_val == val) return;

    digit->current_val = val;
    set_label_pair_val(digit->top_bg_lbl, digit->top_bg_shadow_lbl, val);
    set_label_pair_val(digit->bot_bg_lbl, digit->bot_bg_shadow_lbl, val);

#if LVGL_VERSION_MAJOR == 8
    refresh_lvgl8_flap_sources(digit);
#else
    lv_obj_remove_local_style_prop(digit->top_flap, LV_STYLE_TRANSFORM_SCALE_Y, 0);
    lv_obj_remove_local_style_prop(digit->bot_flap, LV_STYLE_TRANSFORM_SCALE_Y, 0);
#endif
    lv_obj_add_flag(digit->top_flap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(digit->bot_flap, LV_OBJ_FLAG_HIDDEN);
}

void lv_flip_digit_del(lv_flip_digit_t * digit) {
    if (digit) {
        stop_digit_runtime(digit);
#if LVGL_VERSION_MAJOR == 8
        free_lvgl8_flap_bitmaps(digit);
#endif
        if (digit->cont) lv_obj_delete(digit->cont);
        free(digit);
    }
}

// ============================================================================
// ⏰ 完整时钟组合 HH : MM : SS + 日期
// ============================================================================

static lv_flip_digit_t * d_h1 = NULL, * d_h2 = NULL;
static lv_flip_digit_t * d_m1 = NULL, * d_m2 = NULL;
static lv_flip_digit_t * d_s1 = NULL, * d_s2 = NULL;

static lv_timer_t * s_clock_timer = NULL;
static lv_timer_t * s_blink_timer = NULL;

static lv_obj_t * s_dot_objs[4] = {NULL};
static bool s_colon_visible = true;

static lv_obj_t * s_date_label = NULL;
static lv_obj_t * s_clock_outer = NULL;
static lv_obj_t * s_top_status = NULL;
static lv_obj_t * s_city_label = NULL;
static lv_obj_t * s_weather_icon = NULL;
static lv_obj_t * s_temp_label = NULL;
static lv_obj_t * s_temp_degree = NULL;
static lv_obj_t * s_wind_label = NULL;
static bool s_clock_visible = false;
static void (*s_back_cb)(void *user_ctx) = NULL;
static void *s_back_user_ctx = NULL;
static lv_point_t s_touch_start;
static bool s_touch_tracking = false;
static bool s_back_triggered = false;

static const char * weekday_cn[] = {
    "周日", "周一", "周二",
    "周三", "周四", "周五",
    "周六"
};

static bool s_first_sync = true;
static int s_last_yday = -1;

static const lv_image_dsc_t *map_weather_icon(const char *weather) {
    if (!weather || !*weather) return app_assets_get_image(APP_IMAGE_PARTLY_CLOUDY);
    if (strstr(weather, "雷")) return app_assets_get_image(APP_IMAGE_THUNDERSTORM);
    if (strstr(weather, "雪")) return app_assets_get_image(APP_IMAGE_SNOW);
    if (strstr(weather, "雨")) return app_assets_get_image(APP_IMAGE_RAIN);
    if (strstr(weather, "晴")) return app_assets_get_image(APP_IMAGE_SUNNY);
    if (strstr(weather, "多云")) return app_assets_get_image(APP_IMAGE_PARTLY_CLOUDY);
    if (strstr(weather, "阴") || strstr(weather, "云") || strstr(weather, "雾") ||
        strstr(weather, "霾")) {
        return app_assets_get_image(APP_IMAGE_CLOUDY);
    }
    return app_assets_get_image(APP_IMAGE_PARTLY_CLOUDY);
}

static void normalize_temperature(const char *src, char *dst, size_t dst_size) {
    if (!src || !dst || dst_size < 2) return;
    size_t n = 0;
    bool seen_digit = false;
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        if (*p == '-' && !seen_digit) {
            if (n < dst_size - 1) dst[n++] = '-';
        } else if (*p >= '0' && *p <= '9') {
            if (n < dst_size - 1) dst[n++] = *p;
            seen_digit = true;
        } else if (seen_digit) {
            break;
        }
    }
    if (n == 0 && n < dst_size - 1) {
        dst[n++] = '-';
    }
    dst[n] = '\0';
}

static void normalize_inline_spaces(const char *src, char *dst, size_t dst_size) {
    if (!src || !dst || dst_size == 0) return;
    size_t n = 0;
    bool last_space = false;
    for (const unsigned char *p = (const unsigned char *)src; *p && n < dst_size - 1; p++) {
        bool is_space = (*p == ' ' || *p == '\t');
        if (is_space) {
            if (!last_space && n > 0) {
                dst[n++] = ' ';
            }
            last_space = true;
        } else {
            dst[n++] = (char)*p;
            last_space = false;
        }
    }
    while (n > 0 && dst[n - 1] == ' ') {
        n--;
    }
    dst[n] = '\0';
}

static void clear_weather_icon_box(lv_obj_t * obj) {
    if (!obj) return;
    lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_outline_width(obj, 0, 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
}

static void create_wind_icon(lv_obj_t * parent) {
    lv_obj_t * icon = lv_obj_create(parent);
    lv_obj_set_size(icon, 34, 34);
    clear_weather_icon_box(icon);

    for (int i = 0; i < 3; i++) {
        lv_obj_t * line = lv_obj_create(icon);
        lv_obj_set_size(line, i == 1 ? 25 : 18, 3);
        lv_obj_set_style_radius(line, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(line, s_themes[s_theme_idx].date, 0);
        lv_obj_set_style_bg_opa(line, i == 1 ? LV_OPA_COVER : LV_OPA_70, 0);
        lv_obj_set_style_border_width(line, 0, 0);
        lv_obj_set_style_shadow_width(line, 4, 0);
        lv_obj_set_style_shadow_opa(line, LV_OPA_20, 0);
        lv_obj_set_style_shadow_color(line, s_themes[s_theme_idx].colon, 0);
        lv_obj_remove_flag(line, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(line, LV_ALIGN_LEFT_MID, i == 1 ? 3 : 9, -9 + i * 9);
    }
}

static lv_obj_t * create_status_group(lv_obj_t * parent) {
    lv_obj_t * group = lv_obj_create(parent);
    lv_obj_set_size(group, LV_SIZE_CONTENT, 54);
    clear_weather_icon_box(group);
    lv_obj_set_flex_flow(group, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(group, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(group, 8, 0);
    return group;
}

static lv_obj_t * create_status_label(lv_obj_t * parent) {
    lv_obj_t * label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, app_assets_font_body_25(), 0);
    lv_obj_set_style_text_color(label, s_themes[s_theme_idx].date, 0);
    lv_obj_set_style_text_letter_space(label, 0, 0);
    lv_obj_set_style_text_opa(label, LV_OPA_COVER, 0);
    lv_label_set_text(label, "--");
    return label;
}

static lv_obj_t * create_temperature_degree(lv_obj_t * parent) {
    lv_obj_t * marker = lv_obj_create(parent);
    lv_obj_set_size(marker, 6, 6);
    lv_obj_remove_flag(marker, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(marker, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(marker, 1, 0);
    lv_obj_set_style_border_color(marker, s_themes[s_theme_idx].date, 0);
    lv_obj_set_style_radius(marker, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(marker, 0, 0);
    lv_obj_set_style_translate_y(marker, -8, 0);
    return marker;
}

static void update_top_weather_status(void) {
    if (!s_top_status) return;

    // 🔒 用线程安全的快照接口，避免与 MQTT 回调同时写入导致的撕裂结构
    weather_info_t weather = {0};
    weather_service_copy_weather(&weather);
    const char *city = weather_service_get_city();
    if (!city || !*city) {
        city = weather.city[0] ? weather.city : "--";
    }

    if (s_city_label) {
        lv_label_set_text(s_city_label, city);
    }
    if (s_weather_icon) {
        lv_image_set_src(s_weather_icon, map_weather_icon(weather.weather));
    }
    if (s_temp_label) {
        char temp[16];
        normalize_temperature(weather.temperature, temp, sizeof(temp));
        lv_label_set_text(s_temp_label, temp);
    }
    if (s_wind_label) {
        char wind[64];
        normalize_inline_spaces(weather.wind[0] ? weather.wind : "--", wind, sizeof(wind));
        lv_label_set_text(s_wind_label, wind);
    }
}

static void update_clock_timer_cb(lv_timer_t * timer) {
    LV_UNUSED(timer);
    if (!s_clock_visible) return;

    update_top_weather_status();

    time_t now;
    struct tm timeinfo;
    time(&now);
    localtime_r(&now, &timeinfo);

    if (timeinfo.tm_year < 120) {
        s_first_sync = true;
        return;
    }

    int h1 = timeinfo.tm_hour / 10, h2 = timeinfo.tm_hour % 10;
    int m1 = timeinfo.tm_min / 10,  m2 = timeinfo.tm_min % 10;
    int s1 = timeinfo.tm_sec / 10,  s2 = timeinfo.tm_sec % 10;

    if (s_first_sync) {
        ESP_LOGI("FLIP", "⏰ 首次同步时间，直接跳转数字...");
        lv_flip_digit_set_val_no_anim(d_h1, h1);
        lv_flip_digit_set_val_no_anim(d_h2, h2);
        lv_flip_digit_set_val_no_anim(d_m1, m1);
        lv_flip_digit_set_val_no_anim(d_m2, m2);
        lv_flip_digit_set_val_no_anim(d_s1, s1);
        lv_flip_digit_set_val_no_anim(d_s2, s2);
        s_first_sync = false;
    } else {
        uint32_t delay = 0;
        if (d_s2 && d_s2->current_val != s2) { lv_flip_digit_set_val(d_s2, s2, delay); delay += CASCADE_DELAY_MS; }
        if (d_s1 && d_s1->current_val != s1) { lv_flip_digit_set_val(d_s1, s1, delay); delay += CASCADE_DELAY_MS; }
        if (d_m2 && d_m2->current_val != m2) { lv_flip_digit_set_val(d_m2, m2, delay); delay += CASCADE_DELAY_MS; }
        if (d_m1 && d_m1->current_val != m1) { lv_flip_digit_set_val(d_m1, m1, delay); delay += CASCADE_DELAY_MS; }
        if (d_h2 && d_h2->current_val != h2) { lv_flip_digit_set_val(d_h2, h2, delay); delay += CASCADE_DELAY_MS; }
        if (d_h1 && d_h1->current_val != h1) { lv_flip_digit_set_val(d_h1, h1, delay); }
    }

    // 📅 日期仅跨天刷新
    if (s_date_label && s_last_yday != timeinfo.tm_yday) {
        lv_label_set_text_fmt(s_date_label, "%04d-%02d-%02d    %s",
                 timeinfo.tm_year + 1900, timeinfo.tm_mon + 1,
                 timeinfo.tm_mday, weekday_cn[timeinfo.tm_wday % 7]);
        s_last_yday = timeinfo.tm_yday;
    }

    // ⏰ 动态校准定时器周期
    struct timeval tv;
    gettimeofday(&tv, NULL);
    if (s_clock_timer) {
        uint32_t ms_to_next = 1000 - (tv.tv_usec / 1000);
        if (ms_to_next < 50) ms_to_next = 50;
        lv_timer_set_period(s_clock_timer, ms_to_next);
    }

    // 📊 每 10 秒打印堆内存诊断
    if (s2 == 0) {
        ESP_LOGI("FLIP", "📊 堆内存: Free=%u | Min=%u | Internal=%u | SPIRAM=%u",
                 (unsigned)esp_get_free_heap_size(),
                 (unsigned)esp_get_minimum_free_heap_size(),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    }
}

// ⏰ 冒号渐变闪烁回调
static void colon_blink_timer_cb(lv_timer_t * timer) {
    LV_UNUSED(timer);
    if (!s_clock_visible) return;

    s_colon_visible = !s_colon_visible;
    lv_opa_t target = s_colon_visible ? LV_OPA_COVER : LV_OPA_20;
    lv_opa_t start = s_colon_visible ? LV_OPA_20 : LV_OPA_COVER;
    for (int i = 0; i < 4; i++) {
        if (s_dot_objs[i]) {
            lv_anim_t a;
            lv_anim_init(&a);
            lv_anim_set_var(&a, s_dot_objs[i]);
            lv_anim_set_values(&a, start, target);
            lv_anim_set_duration(&a, 300);
            lv_anim_set_exec_cb(&a, anim_opa_cb);
            lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
            lv_anim_start(&a);
        }
    }
}

static void create_colon_dots(lv_obj_t * parent, int idx_start) {
    lv_obj_t * cont = lv_obj_create(parent);
    lv_obj_set_size(cont, DOT_SIZE + 8, s_digit_card_h);
    lv_obj_set_style_bg_opa(cont, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(cont, 0, 0);
    lv_obj_set_style_pad_all(cont, 0, 0);
    lv_obj_remove_flag(cont, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    for (int i = 0; i < 2; i++) {
        int32_t ofs_y = (i == 0) ? -(s_colon_gap_runtime / 2) : (s_colon_gap_runtime / 2);
        lv_obj_t * dot = lv_obj_create(cont);
        lv_obj_set_size(dot, DOT_SIZE, DOT_SIZE);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(dot, s_themes[s_theme_idx].colon, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(dot, 0, 0);
        lv_obj_set_style_shadow_color(dot, CLK_SHADOW_COLOR, 0);
        lv_obj_set_style_shadow_width(dot, 6, 0);
        lv_obj_set_style_shadow_opa(dot, LV_OPA_30, 0);
        lv_obj_set_style_shadow_offset_y(dot, 2, 0);
        lv_obj_align(dot, LV_ALIGN_CENTER, 0, ofs_y);
        s_dot_objs[idx_start + i] = dot;
    }
}

static lv_obj_t * create_digit_group(lv_obj_t * parent, const lv_font_t * font,
                                      lv_flip_digit_t ** d1, lv_flip_digit_t ** d2) {
    lv_obj_t * grp = lv_obj_create(parent);
    lv_obj_set_size(grp, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(grp, 0, 0);
    lv_obj_set_style_border_width(grp, 0, 0);
    lv_obj_set_style_bg_opa(grp, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(grp, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(grp, PAIR_GAP, 0);
    lv_obj_remove_flag(grp, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    *d1 = lv_flip_digit_create(grp, s_digit_card_w, s_digit_card_h, font);
    *d2 = lv_flip_digit_create(grp, s_digit_card_w, s_digit_card_h, font);
    return grp;
}

static void trigger_back_to_main(lv_indev_t * indev) {
    if (s_back_triggered) {
        return;
    }
    s_back_triggered = true;
    s_touch_tracking = false;
    ESP_LOGI("FLIP", "🖱️ 上滑返回主页面");
    if (s_back_cb) {
        s_back_cb(s_back_user_ctx);
    }
    if (indev) {
        lv_indev_wait_release(indev);
    }
}

static void clock_back_event_cb(lv_event_t * e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t * indev = lv_indev_active();
    if (!indev) {
        return;
    }

    if (code == LV_EVENT_GESTURE) {
        if (lv_indev_get_gesture_dir(indev) == LV_DIR_TOP) {
            trigger_back_to_main(indev);
        }
        return;
    }

    if (code == LV_EVENT_PRESSED) {
        lv_indev_get_point(indev, &s_touch_start);
        s_touch_tracking = true;
        s_back_triggered = false;
        return;
    }

    if (code == LV_EVENT_PRESSING && s_touch_tracking) {
        lv_point_t point;
        lv_indev_get_point(indev, &point);
        int32_t dx = point.x - s_touch_start.x;
        int32_t dy = point.y - s_touch_start.y;
        if (dy < -60 && LV_ABS(dy) > LV_ABS(dx) + 20) {
            ESP_LOGI("FLIP", "🔍 检测到上滑 dx=%ld dy=%ld", (long)dx, (long)dy);
            trigger_back_to_main(indev);
        }
        return;
    }

    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        s_touch_tracking = false;
    }
}

static void bind_back_event_tree(lv_obj_t * obj) {
    if (!obj) {
        return;
    }
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(obj, clock_back_event_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(obj, clock_back_event_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(obj, clock_back_event_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(obj, clock_back_event_cb, LV_EVENT_PRESS_LOST, NULL);
    lv_obj_add_event_cb(obj, clock_back_event_cb, LV_EVENT_GESTURE, NULL);

    uint32_t child_count = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < child_count; i++) {
        bind_back_event_tree(lv_obj_get_child(obj, i));
    }
}

// 🛡️ 清理旧时钟资源
static void cleanup_clock_resources(void) {
    if (s_clock_timer) { lv_timer_delete(s_clock_timer); s_clock_timer = NULL; }
    if (s_blink_timer) { lv_timer_delete(s_blink_timer); s_blink_timer = NULL; }

    lv_flip_digit_t ** digits[] = {&d_h1, &d_h2, &d_m1, &d_m2, &d_s1, &d_s2};
    for (int i = 0; i < 6; i++) {
        if (*digits[i]) {
            lv_flip_digit_del(*digits[i]);
            *digits[i] = NULL;
        }
    }
    for (int i = 0; i < 4; i++) s_dot_objs[i] = NULL;
    if (s_clock_outer) {
        lv_obj_delete(s_clock_outer);
        s_clock_outer = NULL;
    }
    if (s_date_label) {
        lv_obj_delete(s_date_label);
        s_date_label = NULL;
    }
    if (s_top_status) {
        lv_obj_delete(s_top_status);
        s_top_status = NULL;
    }
    s_city_label = NULL;
    s_weather_icon = NULL;
    s_temp_label = NULL;
    s_temp_degree = NULL;
    s_wind_label = NULL;
    s_clock_visible = false;
    s_colon_visible = true;
    s_last_yday = -1;
    s_first_sync = true;  // 🛡️ Bug Fix: 重置首次同步标志，横竖屏切换后正确跳转到当前时间
    s_touch_tracking = false;
    s_back_triggered = false;
}

void ui_flip_clock_destroy(void) {
    cleanup_clock_resources();
}

void ui_flip_clock_show(void) {
    if (s_clock_outer) {
        lv_obj_remove_flag(s_clock_outer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_clock_outer);
        if (s_date_label) {
            lv_obj_remove_flag(s_date_label, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_date_label);
        }
        if (s_top_status) {
            lv_obj_remove_flag(s_top_status, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_top_status);
            update_top_weather_status();
        }
        s_clock_visible = true;
        s_first_sync = true;
        update_clock_timer_cb(s_clock_timer);
        if (s_clock_timer) {
            lv_timer_reset(s_clock_timer);
            lv_timer_resume(s_clock_timer);
        }
        if (s_blink_timer) {
            lv_timer_reset(s_blink_timer);
            lv_timer_resume(s_blink_timer);
        }
        s_touch_tracking = false;
        s_back_triggered = false;
        ESP_LOGI("FLIP", "🖥️ 时钟界面已显示");
    }
}

void ui_flip_clock_hide(void) {
    if (s_clock_outer) {
        s_clock_visible = false;
        if (s_clock_timer) lv_timer_pause(s_clock_timer);
        if (s_blink_timer) lv_timer_pause(s_blink_timer);
        lv_flip_digit_t * digits[] = {d_h1, d_h2, d_m1, d_m2, d_s1, d_s2};
        for (int i = 0; i < 6; i++) {
            stop_digit_runtime(digits[i]);
        }
        lv_obj_add_flag(s_clock_outer, LV_OBJ_FLAG_HIDDEN);
        if (s_date_label) {
            lv_obj_add_flag(s_date_label, LV_OBJ_FLAG_HIDDEN);
        }
        if (s_top_status) {
            lv_obj_add_flag(s_top_status, LV_OBJ_FLAG_HIDDEN);
        }
        ESP_LOGI("FLIP", "🖥️ 时钟界面已隐藏");
    }
}

void ui_flip_clock_set_back_cb(void (*cb)(void *user_ctx), void *user_ctx) {
    s_back_cb = cb;
    s_back_user_ctx = user_ctx;
}

void ui_flip_clock_create(lv_obj_t * parent) {
    if (s_clock_outer) {
        ESP_LOGI("FLIP", "🔄 翻页时钟页面已缓存，复用现有对象");
        return;
    }

    ESP_LOGI("FLIP", "🖥️ 翻页时钟界面创建开始 (V31)");

    cleanup_clock_resources();

    // 💾 从 NVS 加载保存的主题
    load_theme_config();

    // 📦 最外层容器
    s_clock_outer = lv_obj_create(parent);
    lv_obj_set_size(s_clock_outer, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_clock_outer, s_themes[s_theme_idx].bg, 0);
    lv_obj_set_style_bg_opa(s_clock_outer, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_clock_outer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(s_clock_outer, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_clock_outer, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_clock_outer, 2, 0);
    lv_obj_set_style_pad_top(s_clock_outer, 0, 0);
    lv_obj_set_style_pad_bottom(s_clock_outer, 0, 0);
    lv_obj_set_style_border_width(s_clock_outer, 0, 0);
    lv_obj_set_style_outline_width(s_clock_outer, 0, 0);
    lv_obj_set_style_radius(s_clock_outer, 0, 0);
    lv_obj_set_style_pad_all(s_clock_outer, 0, 0);

    lv_obj_add_flag(s_clock_outer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_clock_outer, LV_OBJ_FLAG_HIDDEN);

    // 🌤️ 顶部天气状态条: 绝对定位，不参与时钟卡片布局
    s_top_status = lv_obj_create(parent);
    lv_obj_set_size(s_top_status, LV_PCT(100), 54);
    lv_obj_align(s_top_status, LV_ALIGN_TOP_MID, 0, 4);
    clear_weather_icon_box(s_top_status);
    lv_obj_set_style_pad_left(s_top_status, 0, 0);
    lv_obj_set_style_pad_right(s_top_status, 0, 0);
    lv_obj_set_flex_flow(s_top_status, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_top_status, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(s_top_status, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t * left_status = create_status_group(s_top_status);
    lv_obj_set_style_pad_column(left_status, 4, 0);
    s_city_label = create_status_label(left_status);
    lv_obj_set_width(s_city_label, 76);
    lv_obj_set_style_text_align(s_city_label, LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(s_city_label, LV_LABEL_LONG_DOT);
    s_weather_icon = lv_image_create(left_status);
    lv_obj_set_size(s_weather_icon, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_image_set_inner_align(s_weather_icon, LV_IMAGE_ALIGN_CENTER);
    lv_image_set_scale(s_weather_icon, 256);
    lv_obj_remove_flag(s_weather_icon, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    s_temp_label = create_status_label(left_status);
    s_temp_degree = create_temperature_degree(left_status);

    lv_obj_t * right_status = create_status_group(s_top_status);
    create_wind_icon(right_status);
    s_wind_label = create_status_label(right_status);
    lv_obj_set_width(s_wind_label, 132);
    lv_obj_set_style_text_align(s_wind_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(s_wind_label, LV_LABEL_LONG_CLIP);
    update_top_weather_status();

    // ⏰ 时钟行
    lv_obj_t * row = lv_obj_create(s_clock_outer);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_outline_width(row, 0, 0);
    lv_obj_set_style_radius(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, GROUP_GAP, 0);

    const lv_font_t * font = &lv_font_segoeui_260;
    lv_obj_update_layout(s_clock_outer);
    int32_t layout_w = lv_obj_get_width(s_clock_outer);
    int32_t layout_h = lv_obj_get_height(s_clock_outer);
    if (layout_w <= 0 && parent) layout_w = lv_obj_get_width(parent);
    if (layout_h <= 0 && parent) layout_h = lv_obj_get_height(parent);
    if (layout_w <= 0) layout_w = 1280;
    if (layout_h <= 0) layout_h = 452;
    update_clock_layout_metrics(font, layout_w, layout_h);
    align_top_status_to_clock_cards(s_top_status, layout_w);

    create_digit_group(row, font, &d_h1, &d_h2);
    create_colon_dots(row, 0);
    create_digit_group(row, font, &d_m1, &d_m2);
    create_colon_dots(row, 2);
    create_digit_group(row, font, &d_s1, &d_s2);

    ESP_LOGI("FLIP", "✅ 数字组创建完成");

    // 📅 日期行
    s_date_label = lv_label_create(parent);
    lv_label_set_text(s_date_label, "正在同步时间...");
    lv_obj_set_style_text_font(s_date_label, app_assets_font_body_25(), 0);
    lv_obj_set_style_text_color(s_date_label, s_themes[s_theme_idx].date, 0);
    lv_obj_set_style_text_letter_space(s_date_label, 0, 0);
    lv_obj_set_style_text_align(s_date_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_opa(s_date_label, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_date_label, 0, 0);
    lv_obj_set_style_outline_width(s_date_label, 0, 0);
    lv_obj_set_style_pad_all(s_date_label, 0, 0);
    lv_obj_remove_flag(s_date_label, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(s_date_label, LV_ALIGN_BOTTOM_MID, 0, s_date_bottom_offset);
    lv_obj_add_flag(s_date_label, LV_OBJ_FLAG_HIDDEN);

    // ⏰ 定时器
    s_clock_timer = lv_timer_create(update_clock_timer_cb, 1000, NULL);
    s_blink_timer = lv_timer_create(colon_blink_timer_cb, 500, NULL);
    lv_timer_pause(s_clock_timer);
    lv_timer_pause(s_blink_timer);

    bind_back_event_tree(s_clock_outer);

    ESP_LOGI("FLIP", "✅ 翻页时钟 V31 创建完成 (主题: %s)", s_themes[s_theme_idx].name);
}

// ============================================================================
// 🎨 主题切换 (实时应用到所有 LVGL 对象)
// ============================================================================

// 🎨 对单个 digit 应用当前主题色
static void apply_theme_to_digit(lv_flip_digit_t * d) {
    if (!d) return;
    const clk_theme_t * t = &s_themes[s_theme_idx];

    // 静态上下半页背景色
    lv_obj_set_style_bg_color(d->top_bg, t->card_top, 0);
    lv_obj_set_style_bg_color(d->bot_bg, t->card_bot, 0);

    // 翻片背景色
    lv_obj_set_style_bg_color(d->top_flap, t->card_top, 0);
    lv_obj_set_style_bg_color(d->bot_flap, t->card_bot, 0);

    // 文字颜色 (4 个主标签)
    lv_obj_set_style_text_color(d->top_bg_lbl, t->text, 0);
    lv_obj_set_style_text_color(d->bot_bg_lbl, t->text, 0);
    lv_obj_set_style_text_color(d->top_flap_lbl, t->text, 0);
    lv_obj_set_style_text_color(d->bot_flap_lbl, t->text, 0);

    // 高光色
    lv_obj_set_style_bg_color(d->split_highlight, t->highlight, 0);

#if LVGL_VERSION_MAJOR == 8
    refresh_lvgl8_flap_sources(d);
#endif
}

void ui_flip_clock_next_theme(void) {
    s_theme_idx = (s_theme_idx + 1) % THEME_COUNT;
    const clk_theme_t * t = &s_themes[s_theme_idx];

    ESP_LOGI("FLIP", "🎨 切换主题: %s (#%d/%d)", t->name, s_theme_idx + 1, (int)THEME_COUNT);

    // 背景
    if (s_clock_outer) {
        lv_obj_set_style_bg_color(s_clock_outer, t->bg, 0);
    }

    // 所有数字卡片
    lv_flip_digit_t * digits[] = {d_h1, d_h2, d_m1, d_m2, d_s1, d_s2};
    for (int i = 0; i < 6; i++) {
        apply_theme_to_digit(digits[i]);
    }

    // 冒号圆点
    for (int i = 0; i < 4; i++) {
        if (s_dot_objs[i]) {
            lv_obj_set_style_bg_color(s_dot_objs[i], t->colon, 0);
        }
    }

    // 日期文字
    if (s_date_label) {
        lv_obj_set_style_text_color(s_date_label, t->date, 0);
    }
    if (s_top_status) {
        lv_obj_t * labels[] = {s_city_label, s_temp_label, s_wind_label};
        for (int i = 0; i < 3; i++) {
            if (labels[i]) {
                lv_obj_set_style_text_color(labels[i], t->date, 0);
            }
        }
        if (s_temp_degree) {
            lv_obj_set_style_border_color(s_temp_degree, t->date, 0);
        }
    }
    // ⚠️ Bug Fix: NVS 写操作已移至 ui_flip_clock_save_theme()，
    //             由调用方在释放 LVGL 锁后调用，避免阻塞渲染任务
    // 🎨 主屏（状态栏/文字/气泡）跟着一起换，否则切主题后新旧配色割裂
    if (s_theme_changed_cb) {
        s_theme_changed_cb();
    }

}

void ui_flip_clock_save_theme(void) {
    save_theme_config();
}
