// -*- coding: utf-8 -*-
// 无触摸条形屏展示界面。
//
// 横屏版面（GX610 12 寸旋转后的逻辑分辨率 1920x140）：
//   ┌──────┬─────────────┬──────────┬──────────────────┬────┐
//   │ 屏信息│ 实时曲线     │ 频谱柱    │ 滚动字幕          │转圈│
//   │ 运行时│ (lv_chart)  │ (lv_bar) │ (circular scroll) │    │
//   └──────┴─────────────┴──────────┴──────────────────┴────┘
// 竖屏（140x1920）时同样的卡片改为纵向排列、宽度铺满。
//
// 屏上文字用英文：当前 LVGL 只启用了 Montserrat 字库（不含中文字形），
// 写中文会显示成方框。客户如需中文界面，需另行启用 CJK 字库或自制字库。

#include "ui_strip.h"

// ====== 配色 ======
#define COL_BG        0x0B0E13
#define COL_CARD      0x161C26
#define COL_CARD_EDGE 0x263041
#define COL_TEXT      0xE6EAF0
#define COL_TEXT_DIM  0x8A94A6
#define COL_ACCENT    0x4FC3F7
#define COL_ACCENT2   0x7C4DFF
#define COL_ACCENT3   0x66BB6A

// ====== 版面几何 ======
#define STRIP_PAD         10
#define STRIP_GAP         12
// 横屏各卡片宽度（剩余宽度全部给滚动字幕）
#define STRIP_W_INFO      330
#define STRIP_W_CHART     560
#define STRIP_W_EQ        380
#define STRIP_W_SPIN      120
// 竖屏各卡片高度（滚动字幕固定高度，其余按比例）
#define STRIP_H_INFO      200
#define STRIP_H_CHART     520
#define STRIP_H_EQ        520
#define STRIP_H_MARQUEE   60
#define STRIP_H_SPIN      120

#define STRIP_CHART_POINTS  120
#define STRIP_EQ_BARS       16

static lv_style_t s_st_card;
static bool s_styles_inited;

static lv_obj_t *s_root;
static lv_obj_t *s_card_info, *s_card_chart, *s_card_eq, *s_card_marquee, *s_card_spin;
static lv_obj_t *s_uptime_label;
static lv_obj_t *s_chart;
static lv_chart_series_t *s_ser_a, *s_ser_b;
static lv_obj_t *s_eq_bars[STRIP_EQ_BARS];
static uint32_t s_uptime_s;
static int16_t s_phase;

static void strip_init_styles(void)
{
    if (s_styles_inited) {
        return;
    }
    s_styles_inited = true;

    lv_style_init(&s_st_card);
    lv_style_set_bg_opa(&s_st_card, LV_OPA_COVER);
    lv_style_set_bg_color(&s_st_card, lv_color_hex(COL_CARD));
    lv_style_set_border_width(&s_st_card, 1);
    lv_style_set_border_color(&s_st_card, lv_color_hex(COL_CARD_EDGE));
    lv_style_set_radius(&s_st_card, 12);
    lv_style_set_pad_all(&s_st_card, 10);
}

static lv_obj_t *strip_card_create(lv_obj_t *parent)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_remove_style_all(card);
    lv_obj_add_style(card, &s_st_card, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return card;
}

// 按当前逻辑分辨率在横排 / 竖排之间切换（BOOT 键旋转后由显示事件触发）
static void strip_apply_layout(int32_t w, int32_t h)
{
    const bool landscape = w >= h;
    lv_obj_set_flex_flow(s_root, landscape ? LV_FLEX_FLOW_ROW : LV_FLEX_FLOW_COLUMN);

    if (landscape) {
        lv_obj_set_size(s_card_info, STRIP_W_INFO, LV_PCT(100));
        lv_obj_set_size(s_card_chart, STRIP_W_CHART, LV_PCT(100));
        lv_obj_set_size(s_card_eq, STRIP_W_EQ, LV_PCT(100));
        lv_obj_set_size(s_card_marquee, 0, LV_PCT(100));
        lv_obj_set_flex_grow(s_card_marquee, 1);
        lv_obj_set_size(s_card_spin, STRIP_W_SPIN, LV_PCT(100));
    } else {
        lv_obj_set_flex_grow(s_card_marquee, 0);
        lv_obj_set_size(s_card_info, LV_PCT(100), STRIP_H_INFO);
        lv_obj_set_size(s_card_chart, LV_PCT(100), STRIP_H_CHART);
        lv_obj_set_size(s_card_eq, LV_PCT(100), STRIP_H_EQ);
        lv_obj_set_size(s_card_marquee, LV_PCT(100), STRIP_H_MARQUEE);
        lv_obj_set_size(s_card_spin, LV_PCT(100), STRIP_H_SPIN);
    }
}

static void strip_resolution_cb(lv_event_t *e)
{
    lv_display_t *disp = lv_event_get_target(e);
    strip_apply_layout(lv_display_get_horizontal_resolution(disp),
                       lv_display_get_vertical_resolution(disp));
}

// ====== 定时器（均在 LVGL 任务上下文执行，无需另外加锁）======
static void strip_uptime_timer_cb(lv_timer_t *t)
{
    (void)t;
    s_uptime_s++;
    lv_label_set_text_fmt(s_uptime_label, "%02lu:%02lu:%02lu",
                          (unsigned long)(s_uptime_s / 3600),
                          (unsigned long)(s_uptime_s / 60 % 60),
                          (unsigned long)(s_uptime_s % 60));
}

static void strip_chart_timer_cb(lv_timer_t *t)
{
    (void)t;
    // lv_trigo_sin 输入角度（度），输出 ±32767，>> LV_TRIGO_SHIFT 归一化
    s_phase = (int16_t)((s_phase + 6) % 360);
    const int32_t a = 50 + ((lv_trigo_sin(s_phase) * 35) >> LV_TRIGO_SHIFT)
                      + (int32_t)lv_rand(0, 6) - 3;
    const int32_t b = 50 + ((lv_trigo_sin((int16_t)((s_phase * 2 + 90) % 360)) * 20) >> LV_TRIGO_SHIFT)
                      + (int32_t)lv_rand(0, 10) - 5;
    lv_chart_set_next_value(s_chart, s_ser_a, a);
    lv_chart_set_next_value(s_chart, s_ser_b, b);
}

static void strip_eq_timer_cb(lv_timer_t *t)
{
    (void)t;
    for (int i = 0; i < STRIP_EQ_BARS; ++i) {
        // 低频段整体偏高，模拟常见音乐频谱的形状
        const uint32_t top = 100 - (uint32_t)i * 3;
        lv_bar_set_value(s_eq_bars[i], (int32_t)lv_rand(10, top), LV_ANIM_ON);
    }
}

// ====== 各卡片内容 ======
static void strip_build_info(lv_obj_t *card)
{
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);

    lv_obj_t *title = lv_label_create(card);
    lv_label_set_text(title, "GX610 12\" Strip");
    lv_obj_set_width(title, LV_PCT(100));
    lv_obj_set_style_text_font(title, &lv_font_montserrat_26, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);

    lv_obj_t *sub = lv_label_create(card);
    lv_label_set_text_fmt(sub, "1920 x 140  |  LVGL %d.%d.%d  |  No Touch",
                          LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH);
    lv_obj_set_width(sub, LV_PCT(100));
    lv_obj_set_style_text_font(sub, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(COL_TEXT_DIM), 0);

    s_uptime_label = lv_label_create(card);
    lv_label_set_text(s_uptime_label, "00:00:00");
    lv_obj_set_style_text_font(s_uptime_label, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_uptime_label, lv_color_hex(COL_ACCENT3), 0);
}

static void strip_build_chart(lv_obj_t *card)
{
    s_chart = lv_chart_create(card);
    lv_obj_set_size(s_chart, LV_PCT(100), LV_PCT(100));
    lv_obj_remove_flag(s_chart, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(s_chart, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_chart, 0, 0);
    lv_obj_set_style_pad_all(s_chart, 0, 0);
    lv_obj_set_style_line_color(s_chart, lv_color_hex(COL_CARD_EDGE), 0);
    lv_obj_set_style_line_width(s_chart, 3, LV_PART_ITEMS);
    // 不画数据点圆点，只保留折线
    lv_obj_set_style_width(s_chart, 0, LV_PART_INDICATOR);
    lv_obj_set_style_height(s_chart, 0, LV_PART_INDICATOR);

    lv_chart_set_type(s_chart, LV_CHART_TYPE_LINE);
    lv_chart_set_update_mode(s_chart, LV_CHART_UPDATE_MODE_SHIFT);
    lv_chart_set_point_count(s_chart, STRIP_CHART_POINTS);
    lv_chart_set_axis_range(s_chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
    lv_chart_set_div_line_count(s_chart, 3, 0);
    s_ser_a = lv_chart_add_series(s_chart, lv_color_hex(COL_ACCENT), LV_CHART_AXIS_PRIMARY_Y);
    s_ser_b = lv_chart_add_series(s_chart, lv_color_hex(COL_ACCENT2), LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_set_all_values(s_chart, s_ser_a, 50);
    lv_chart_set_all_values(s_chart, s_ser_b, 50);
}

static void strip_build_eq(lv_obj_t *card)
{
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(card, 4, 0);

    for (int i = 0; i < STRIP_EQ_BARS; ++i) {
        lv_obj_t *bar = lv_bar_create(card);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        // 高 > 宽时 LVGL 9 自动按竖向柱子绘制
        lv_obj_set_height(bar, LV_PCT(100));
        lv_obj_set_flex_grow(bar, 1);
        lv_bar_set_range(bar, 0, 100);
        lv_obj_set_style_radius(bar, 3, LV_PART_MAIN);
        lv_obj_set_style_radius(bar, 3, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(bar, lv_color_hex(COL_CARD_EDGE), LV_PART_MAIN);
        lv_obj_set_style_bg_color(bar, lv_color_hex(COL_ACCENT), LV_PART_INDICATOR);
        lv_obj_set_style_bg_grad_color(bar, lv_color_hex(COL_ACCENT2), LV_PART_INDICATOR);
        lv_obj_set_style_bg_grad_dir(bar, LV_GRAD_DIR_VER, LV_PART_INDICATOR);
        lv_obj_set_style_anim_duration(bar, 120, LV_PART_MAIN);
        lv_bar_set_value(bar, 20, LV_ANIM_OFF);
        s_eq_bars[i] = bar;
    }
}

static void strip_build_marquee(lv_obj_t *card)
{
    lv_obj_t *label = lv_label_create(card);
    lv_obj_set_width(label, LV_PCT(100));
    lv_obj_center(label);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    lv_label_set_text_fmt(label,
                          "ESP32-P4 MIPI-DSI  *  GX610 12-inch 1920x140 bar display  *  "
                          "LVGL %d.%d.%d running without touch  *  ",
                          LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(COL_TEXT), 0);
}

static void strip_build_spin(lv_obj_t *card)
{
    lv_obj_t *spinner = lv_spinner_create(card);
    lv_obj_set_size(spinner, 80, 80);
    lv_obj_center(spinner);
    lv_obj_set_style_arc_width(spinner, 8, LV_PART_MAIN);
    lv_obj_set_style_arc_width(spinner, 8, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(spinner, lv_color_hex(COL_CARD_EDGE), LV_PART_MAIN);
    lv_obj_set_style_arc_color(spinner, lv_color_hex(COL_ACCENT), LV_PART_INDICATOR);
}

void ui_strip_create(lv_obj_t *parent)
{
    strip_init_styles();

    s_root = parent ? parent : lv_screen_active();
    lv_obj_set_style_bg_color(s_root, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_root, STRIP_PAD, 0);
    lv_obj_set_style_pad_gap(s_root, STRIP_GAP, 0);
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_align(s_root, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    s_card_info = strip_card_create(s_root);
    s_card_chart = strip_card_create(s_root);
    s_card_eq = strip_card_create(s_root);
    s_card_marquee = strip_card_create(s_root);
    s_card_spin = strip_card_create(s_root);

    strip_build_info(s_card_info);
    strip_build_chart(s_card_chart);
    strip_build_eq(s_card_eq);
    strip_build_marquee(s_card_marquee);
    strip_build_spin(s_card_spin);

    lv_display_t *disp = lv_obj_get_display(s_root);
    strip_apply_layout(lv_display_get_horizontal_resolution(disp),
                       lv_display_get_vertical_resolution(disp));
    lv_display_add_event_cb(disp, strip_resolution_cb, LV_EVENT_RESOLUTION_CHANGED, NULL);

    lv_timer_create(strip_uptime_timer_cb, 1000, NULL);
    lv_timer_create(strip_chart_timer_cb, 40, NULL);
    lv_timer_create(strip_eq_timer_cb, 120, NULL);
}
