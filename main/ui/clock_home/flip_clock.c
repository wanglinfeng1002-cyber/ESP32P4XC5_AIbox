// -*- coding: utf-8 -*-
// 来源：AC792N-XiaoZhi-XL/components/flip_clock。保留原版时分翻片、月历、天气、配色和图标。
// P4 适配：系统时间、PSRAM、Wi-Fi 和控制回调；不接入杰理蓝牙、旋钮或开机动画。
#include "flip_clock.h"
#include "flip_clock_weather_icons.h"
#include "app_assets.h"
#include "weather_service.h"
#include "xz_reminder.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
// LVGL 9.5 的图像缓存接口；升级 LVGL 时需复核此头文件路径。
#include "src/misc/cache/instance/lv_image_cache.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
LV_FONT_DECLARE(lv_font_segoeui_260);
#define FCLK_LOG(fmt, ...) ESP_LOGI("clock_home", fmt, ##__VA_ARGS__)
struct clock_time { unsigned year, month, day, hour, min, sec; };
static int clock_read_rtc(struct clock_time *st) {
    time_t now = time(NULL);
    struct tm tm_now;
    if (!localtime_r(&now, &tm_now) || tm_now.tm_year < 125) return -1;
    *st = (struct clock_time){tm_now.tm_year + 1900, tm_now.tm_mon + 1,
        tm_now.tm_mday, tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec};
    return 0;
}
static void (*s_action_cb)(flip_action_t, int);
static int s_volume = 70, s_brightness = 100;
static int s_wifi_level;
static lv_obj_t *s_wifi_status;
static lv_obj_t *s_notice_bar, *s_notice_title, *s_notice_detail;
static char s_notice_title_text[128], s_notice_detail_text[512];
static bool s_notice_popup;
void flip_clock_set_action_cb(void (*cb)(flip_action_t, int)) { s_action_cb = cb; }
void flip_clock_set_control_values(int volume, int brightness) {
    s_volume = volume; s_brightness = brightness;
}
static int clock_weekday(int year, int month, int day)
{
    if (month < 3) {
        month += 12;
        year--;
    }
    int K = year % 100;
    int J = year / 100;
    int h = (day + 13 * (month + 1) / 5 + K + K / 4 + J / 4 + 5 * J) % 7;
    return (h + 6) % 7;
}
#define DIGIT_W            150
#define DIGIT_H_MAX        236
#define DIGIT_H_MIN        230
#define CARD_RADIUS        20
#define SPLIT_H            3
#define PAIR_GAP           10
#define COLON_W            36
#define DOT_SIZE           14
#define DOT_GAP            44
#define ANIM_TIME_MS       900
#define CASCADE_DELAY_MS   60
#define TEXT_SHADOW_OFS    3
#define TOP_BAR_H          54
#define DATE_BAR_H         42

#define DIGIT_SHRINK_PX    10

#define CAL_PANEL_W        580
#define CAL_PANEL_MARGIN   16
#define CAL_ROWS           6
#define CAL_CELL_W         78
#define CAL_CELL_H         36
#define CAL_WEEKHDR_H      30
#define CLOCK_ZONE_W       (1280 - CAL_PANEL_W)

#define RP_STATUS_H        58
#define RP_WEATHER_H       0

#define WX_BAR_H           56
#define RP_BTN_H           64
#define RP_BTN_W           150

#define CAL_GRID_TOP       (RP_STATUS_H + 30)

#define BRAND_MARK_SIZE    50
#define BRAND_MARK_X       44
#define BOTTOM_TEXT_X      44
#define BOTTOM_JI_DX       336
#define BOTTOM_JI_X        (BOTTOM_TEXT_X + BOTTOM_JI_DX)

#define COLON_BLINK_MS     500
#define COLON_OPA_LOW      ((lv_opa_t)60)

#define CLK_BG_HEX         0x000000
#define CLK_BG             lv_color_hex(CLK_BG_HEX)
#define CLK_TEXT_SHADOW    lv_color_hex(0x000000)
#define CLK_SPLIT_COLOR    lv_color_hex(0x000000)

typedef struct {
    const char *name;
    uint32_t face_top;
    uint32_t face_bot;
    uint32_t edge_hi;
    uint32_t edge_lo;
    uint32_t text;
    uint32_t subtext;
    uint32_t accent;
} flip_theme_t;

static const flip_theme_t s_themes[] = {
    {   "暖琥珀",
        0x4A3826, 0x453422, 0x7A5C3E, 0x140C06, 0xFFF6EA, 0xC7AC8E, 0xFFB25E
    },

    {   "浅灰",
        0x54565C, 0x4F5157, 0x767980, 0x15161A, 0xFFFFFF, 0xA8ACB4, 0xC8D2DE
    },
    {   "午夜蓝",
        0x2E3E5C, 0x2A3A56, 0x4A6288, 0x0A0F18, 0xF2F7FF, 0x93A6C4, 0x6FA8FF
    },
};
#define THEME_CNT          ((int)(sizeof(s_themes) / sizeof(s_themes[0])))

#define THEME_AUTO_ROTATE  0

#define THEME_ROTATE_MS    (120 * 1000)
#define REBAKE_STEP_MS     400

#define THEME_POLL_MS      5000

static uint32_t mix24(uint32_t a, uint32_t b, int num, int den)
{
    int r = (int)((a >> 16) & 0xFF) + ((int)((b >> 16) & 0xFF) - (int)((a >> 16) & 0xFF)) * num / den;
    int g = (int)((a >>  8) & 0xFF) + ((int)((b >>  8) & 0xFF) - (int)((a >>  8) & 0xFF)) * num / den;
    int c = (int)((a      ) & 0xFF) + ((int)((b      ) & 0xFF) - (int)((a      ) & 0xFF)) * num / den;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)c;
}

static const flip_theme_t *theme_at(int idx)
{
    idx %= THEME_CNT;
    if (idx < 0) {
        idx += THEME_CNT;
    }
    return &s_themes[idx];
}

static lv_color_t home_icon_line_color(const flip_theme_t *th)
{
    return lv_color_hex(mix24(th->accent, th->text, 1, 3));
}

static lv_color_t home_icon_fill_color(const flip_theme_t *th)
{
    return lv_color_hex(mix24(th->accent, th->edge_hi, 1, 3));
}

static const char *const s_digit_str[] = {
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9"
};

static int32_t s_card_w = DIGIT_W;
static int32_t s_card_h = DIGIT_H_MAX;
static int32_t s_text_y_offset;

#define BMP_CNT        10
#define BMP_TOP        0
#define BMP_BOT        1
#define FLAP_DARK_OPA  ((lv_opa_t)170)

static uint8_t       *s_bmp_mem[BMP_CNT][2];
static lv_image_dsc_t s_bmp_dsc[BMP_CNT][2];
static int32_t        s_bmp_card_w, s_bmp_card_h;
static int            s_bmp_theme = -1;
static uint8_t             s_bmp_ready;
static int            s_theme_idx;
static uint32_t            s_theme_next_ms __attribute__((unused));

typedef struct {
    lv_obj_t *cont;
    lv_obj_t *top_bg,   *bot_bg;
    lv_obj_t *top_flap, *bot_flap;
    lv_obj_t *split_highlight;

    int  current_val;
    uint8_t   animating;
} flip_digit_t;

#define DIGIT_COUNT   4

struct flip_clock {
    lv_obj_t *root;
    lv_obj_t *digit_row;
    flip_digit_t digits[DIGIT_COUNT];

    lv_obj_t *wx_icon;
    lv_obj_t *wx_city;
    lv_obj_t *wx_text;
    lv_obj_t *wx_temp;
    lv_obj_t *wx_wind;

    lv_obj_t *brand_mark;
    lv_obj_t *date_lbl;
    uint8_t cal_valid;

    lv_obj_t *cal_panel;
    lv_obj_t *cal_title;
    lv_obj_t *cal_cell[CAL_ROWS * 7];
    lv_obj_t *btn_vol, *btn_bright, *btn_mic;
    lv_obj_t *cal_wd[7];
    lv_obj_t *btn_ico[3];
    lv_obj_t *btn_obj[3];
    lv_obj_t *wifi_bar[4];
    lv_obj_t *wifi_hit;
    lv_obj_t *alarm_icon;
    lv_obj_t *alarm_badge;
    lv_obj_t *ico_batt, *batt_cap;
    lv_obj_t *batt_fill, *lbl_batt;

    int st_wifi_level;
    int st_batt_pct;
    int st_batt_chg;
    int st_theme;

    lv_obj_t *rem_icon;
    lv_obj_t *rem_badge;
    int st_rem_cnt;
    int last_day;
    lv_obj_t *colon_dot[4];
    int colon_dot_cnt;
    lv_timer_t *colon_timer;
    int colon_on;

    lv_timer_t *tick_timer;

    lv_timer_t *theme_timer;
    lv_timer_t *rebake_timer;
    int rebake_val;
    int rebake_theme;

    uint8_t visible;
    int last_sec;
    int last_min;
};

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static const lv_font_t *status_font(void)
{
    const lv_font_t *f = app_assets_font_ui_25();
    return f ? f : LV_FONT_DEFAULT;
}

static const lv_font_t *small_font(void)
{
    const lv_font_t *f = app_assets_get_font_20();
    return f ? f : status_font();
}

static const lv_image_dsc_t *map_weather_image(const char *w)
{
    if (!w || !w[0]) {
        return &flip_weather_img_partly_cloudy;
    }
    if (strstr(w, "雷")) {
        return &flip_weather_img_thunderstorm;
    }
    if (strstr(w, "雪")) {
        return &flip_weather_img_snow;
    }
    if (strstr(w, "雨")) {
        return &flip_weather_img_rain;
    }
    if (strstr(w, "晴")) {
        return &flip_weather_img_sunny;
    }
    if (strstr(w, "多云")) {
        return &flip_weather_img_partly_cloudy;
    }
    if (strstr(w, "阴") || strstr(w, "云") || strstr(w, "雾") || strstr(w, "霾")) {
        return &flip_weather_img_cloudy;
    }
    return &flip_weather_img_partly_cloudy;
}

static void plain_obj_init(lv_obj_t *o)
{
    lv_obj_remove_style_all(o);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
}

typedef enum {
    HOME_ICON_PLAN = 0,
    HOME_ICON_ALARM,
    HOME_ICON_VOLUME,
    HOME_ICON_BRIGHTNESS,
    HOME_ICON_AI_CHAT,
} home_icon_kind_t;

#include "flip_clock_home_icons.inc"

static void home_icon_set_palette(lv_obj_t *root, lv_color_t main_color,
                                  lv_color_t highlight_color)
{
    if (!root) {
        return;
    }
    lv_color_t color = lv_obj_get_user_data(root) ? highlight_color : main_color;
    lv_obj_set_style_bg_color(root, color, 0);
    lv_obj_set_style_border_color(root, color, 0);
    lv_obj_set_style_line_color(root, color, 0);
    lv_obj_set_style_arc_color(root, color, 0);
    lv_obj_set_style_text_color(root, color, 0);
    lv_obj_set_style_image_recolor(root, color, 0);
    lv_obj_set_style_image_recolor_opa(root, LV_OPA_COVER, 0);
    uint32_t n = lv_obj_get_child_count(root);
    for (uint32_t i = 0; i < n; i++) {
        home_icon_set_palette(lv_obj_get_child(root, i),
                              main_color, highlight_color);
    }
}

static lv_obj_t *home_icon_layer(lv_obj_t *parent, const lv_image_dsc_t *src,
                                 lv_color_t color, bool highlight)
{
    lv_obj_t *img = lv_image_create(parent);
    lv_image_set_src(img, src);
    lv_obj_set_style_image_recolor(img, color, 0);
    lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(img);
    if (highlight) {
        lv_obj_set_user_data(img, (void *)(uintptr_t)1);
    }
    return img;
}

static lv_obj_t *home_icon_create(lv_obj_t *parent, home_icon_kind_t kind,
                                  lv_color_t main_color,
                                  lv_color_t highlight_color)
{
    lv_obj_t *root = lv_obj_create(parent);
    plain_obj_init(root);
    lv_obj_set_size(root, 40, 40);
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_center(root);

    if ((unsigned)kind < HOME_ICON_ASSET_COUNT) {
        home_icon_layer(root, &s_home_icon_main_dsc[kind], main_color, false);
        home_icon_layer(root, &s_home_icon_highlight_dsc[kind], highlight_color, true);
    }
    return root;
}

static uint16_t blend565(uint16_t fg, uint16_t bg, int cover)
{
    int fr = (fg >> 11) & 0x1F, fg6 = (fg >> 5) & 0x3F, fb = fg & 0x1F;
    int br = (bg >> 11) & 0x1F, bg6 = (bg >> 5) & 0x3F, bb = bg & 0x1F;
    int r = (fr * cover + br * (16 - cover)) >> 4;
    int g = (fg6 * cover + bg6 * (16 - cover)) >> 4;
    int b = (fb  * cover + bb  * (16 - cover)) >> 4;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static uint16_t blend565_a8(uint16_t fg, uint16_t bg, uint8_t a)
{
    if (a >= 255) {
        return fg;
    }
    int fr = (fg >> 11) & 0x1F, fgc = (fg >> 5) & 0x3F, fb = fg & 0x1F;
    int br = (bg >> 11) & 0x1F, bgc = (bg >> 5) & 0x3F, bb = bg & 0x1F;
    int r = (fr * a + br * (255 - a) + 127) / 255;
    int g = (fgc * a + bgc * (255 - a) + 127) / 255;
    int b = (fb * a + bb * (255 - a) + 127) / 255;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static void fill_row(uint8_t *data, uint32_t stride, int32_t y, int32_t w, uint16_t c)
{
    uint16_t *p = (uint16_t *)(data + (size_t)y * stride);
    for (int32_t x = 0; x < w; x++) {
        p[x] = c;
    }
}

static void paint_card_face(uint8_t *data, uint32_t stride,
                            int32_t w, int32_t h, int is_top,
                            const flip_theme_t *th)
{
    if (w < 4 || h < 6) {
        return;
    }

#if 1

    {
        uint16_t face = lv_color_to_u16(lv_color_hex(is_top ? th->face_top : th->face_bot));
        uint16_t seam = lv_color_to_u16(lv_color_hex(th->edge_lo));

        for (int32_t y = 0; y < h; y++) {

            int32_t d_fold = is_top ? (h - 1 - y) : y;
            fill_row(data, stride, y, w, d_fold < 2 ? seam : face);
        }
    }
    return;
#else

    uint32_t face24 = is_top ? th->face_top : th->face_bot;

    uint16_t face = lv_color_to_u16(lv_color_hex(face24));
    uint16_t hi   = lv_color_to_u16(lv_color_hex(th->edge_hi));
    uint16_t lo   = lv_color_to_u16(lv_color_hex(th->edge_lo));
    uint16_t hi2  = lv_color_to_u16(lv_color_hex(mix24(th->edge_hi, face24, 1, 2)));
    uint16_t lo2  = lv_color_to_u16(lv_color_hex(mix24(th->edge_lo, face24, 1, 2)));
    uint16_t fold1 = lv_color_to_u16(lv_color_hex(mix24(face24, th->edge_lo, 1, 4)));
    uint16_t fold2 = lv_color_to_u16(lv_color_hex(mix24(face24, th->edge_lo, 1, 2)));
    uint16_t fold3 = lv_color_to_u16(lv_color_hex(mix24(face24, th->edge_lo, 3, 4)));
    uint16_t lip1  = lv_color_to_u16(lv_color_hex(mix24(face24, th->edge_hi, 2, 5)));
    uint16_t lip2  = lv_color_to_u16(lv_color_hex(mix24(face24, th->edge_hi, 1, 5)));

    for (int32_t y = 0; y < h; y++) {
        uint16_t c = face;

        if (is_top) {
            if (y == 0) {
                c = hi;
            } else if (y == 1) {
                c = hi2;
            } else if (y == h - 3) {
                c = fold1;
            } else if (y == h - 2) {
                c = fold2;
            } else if (y == h - 1) {
                c = fold3;
            }
        } else {
            if (y == 0) {
                c = lip1;
            } else if (y == 1) {
                c = lip2;
            } else if (y == h - 2) {
                c = lo2;
            } else if (y == h - 1) {
                c = lo;
            }
        }

        fill_row(data, stride, y, w, c);

        uint16_t *p = (uint16_t *)(data + (size_t)y * stride);
        p[0]     = blend565(hi, p[0],     7);
        p[1]     = blend565(hi, p[1],     3);
        p[w - 2] = blend565(lo, p[w - 2], 3);
        p[w - 1] = blend565(lo, p[w - 1], 7);
    }
#endif
}

static void round_card_corners(uint8_t *data, uint32_t stride,
                               int32_t w, int32_t h, int32_t r,
                               int is_top, lv_color_t bg)
{
    if (r <= 0 || r > w / 2 || r > h) {
        return;
    }
    uint16_t bg16 = lv_color_to_u16(bg);
    const int32_t r8 = r * 8;

    for (int32_t cy = 0; cy < r; cy++) {
        int32_t y = is_top ? cy : (h - 1 - cy);
        uint16_t *row = (uint16_t *)(data + (size_t)y * stride);

        for (int32_t cx = 0; cx < r; cx++) {
            int cover = 0;
            for (int sy = 0; sy < 4; sy++) {
                int32_t dy = r8 - (cy * 8 + sy * 2 + 1);
                for (int sx = 0; sx < 4; sx++) {
                    int32_t dx = r8 - (cx * 8 + sx * 2 + 1);
                    if (dx * dx + dy * dy <= r8 * r8) {
                        cover++;
                    }
                }
            }
            if (cover == 16) {
                continue;
            }
            row[cx]         = blend565(row[cx],         bg16, cover);
            row[w - 1 - cx] = blend565(row[w - 1 - cx], bg16, cover);
        }
    }
}

static void free_digit_bitmaps(void)
{
    for (int v = 0; v < BMP_CNT; v++) {
        for (int i = 0; i < 2; i++) {
            if (s_bmp_mem[v][i]) {
                free(s_bmp_mem[v][i]);
                s_bmp_mem[v][i] = NULL;
            }
        }
    }
    memset(s_bmp_dsc, 0, sizeof(s_bmp_dsc));
    s_bmp_ready = 0;
    s_bmp_theme = -1;
}

static const uint8_t *render_glyph_argb(lv_obj_t *canvas, const lv_font_t *font,
                                        int val, int32_t w, int32_t line_h,
                                        uint8_t **out_mem, uint32_t *out_stride)
{
    lv_color_format_t cf = LV_COLOR_FORMAT_ARGB8888;
    uint32_t stride = lv_draw_buf_width_to_stride((uint32_t)w, cf);
    size_t   sz     = (size_t)stride * (size_t)line_h + LV_DRAW_BUF_ALIGN;

    uint8_t *buf = (uint8_t *)heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        FCLK_LOG(" 数字 %d 字形图分配失败(需 %u 字节)", val, (unsigned)sz);
        return NULL;
    }

    lv_canvas_set_buffer(canvas, buf, w, line_h, cf);
    lv_canvas_fill_bg(canvas, lv_color_black(), LV_OPA_TRANSP);

    lv_layer_t layer;
    lv_canvas_init_layer(canvas, &layer);
    lv_draw_label_dsc_t ld;
    lv_draw_label_dsc_init(&ld);
    ld.font  = font;
    ld.align = LV_TEXT_ALIGN_CENTER;
    ld.text  = s_digit_str[val];
    ld.color = lv_color_white();
    ld.opa   = LV_OPA_COVER;
    lv_area_t area = { 0, 0, w - 1, line_h - 1 };
    lv_draw_label(&layer, &ld, &area);
    lv_canvas_finish_layer(canvas, &layer);

    const lv_image_dsc_t *img = lv_canvas_get_image(canvas);
    *out_mem    = buf;
    *out_stride = img->header.stride;
    return img->data;
}

static void blit_glyph_scaled(uint8_t *dst, uint32_t dst_stride,
                              int32_t dst_w, int32_t dst_h,
                              const uint8_t *src, uint32_t src_stride,
                              int32_t src_w, int32_t src_h,
                              int32_t x0, int32_t y0, int32_t out_w, int32_t out_h,
                              uint16_t color, uint8_t opa)
{
    if (out_w < 1 || out_h < 1 || src_w < 2 || src_h < 2) {
        return;
    }

    int32_t step_x = (int32_t)(((int64_t)src_w << 16) / out_w);
    int32_t step_y = (int32_t)(((int64_t)src_h << 16) / out_h);
    int32_t fy = step_y / 2 - (1 << 15);

    for (int32_t dy = 0; dy < out_h; dy++, fy += step_y) {
        int32_t Y = y0 + dy;
        if (Y < 0 || Y >= dst_h) {
            continue;
        }
        int32_t  sy = fy >> 16;
        uint32_t wy = ((uint32_t)fy >> 8) & 0xFF;
        if (fy < 0) {
            sy = 0;
            wy = 0;
        } else if (sy >= src_h - 1) {
            sy = src_h - 2;
            wy = 255;
        }

        const uint8_t *r0 = src + (size_t)sy * src_stride;
        const uint8_t *r1 = r0 + src_stride;
        uint16_t *drow = (uint16_t *)(dst + (size_t)Y * dst_stride);

        int32_t fx = step_x / 2 - (1 << 15);
        for (int32_t dx = 0; dx < out_w; dx++, fx += step_x) {
            int32_t X = x0 + dx;
            if (X < 0 || X >= dst_w) {
                continue;
            }
            int32_t  sx = fx >> 16;
            uint32_t wx = ((uint32_t)fx >> 8) & 0xFF;
            if (fx < 0) {
                sx = 0;
                wx = 0;
            } else if (sx >= src_w - 1) {
                sx = src_w - 2;
                wx = 255;
            }

            uint32_t a00 = r0[sx * 4 + 3], a01 = r0[sx * 4 + 7];
            uint32_t a10 = r1[sx * 4 + 3], a11 = r1[sx * 4 + 7];
            uint32_t top = a00 * (255 - wx) + a01 * wx;
            uint32_t bot = a10 * (255 - wx) + a11 * wx;
            uint32_t a   = (top * (255 - wy) + bot * wy) / (255 * 255);
            a = a * opa / 255;
            if (!a) {
                continue;
            }
            drow[X] = blend565_a8(color, drow[X], (uint8_t)a);
        }
    }
}

static int render_digit_half(lv_obj_t *canvas,
                             const flip_theme_t *th,
                             const uint8_t *glyph, uint32_t glyph_stride,
                             int is_top, int32_t w, int32_t half_h,
                             int32_t label_y, int32_t line_h,
                             uint8_t **out_mem, lv_image_dsc_t *out_dsc)
{
    lv_color_format_t cf = LV_COLOR_FORMAT_RGB565;
    uint32_t stride = lv_draw_buf_width_to_stride((uint32_t)w, cf);
    size_t   sz     = (size_t)stride * (size_t)half_h + LV_DRAW_BUF_ALIGN;

    uint8_t *buf = (uint8_t *)heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        FCLK_LOG(" %s半页位图分配失败(需 %u 字节)",
                 is_top ? "上" : "下", (unsigned)sz);
        return -1;
    }

    lv_canvas_set_buffer(canvas, buf, w, half_h, cf);

    lv_draw_buf_t *db = lv_canvas_get_draw_buf(canvas);
    paint_card_face(db->data, db->header.stride, w, half_h, is_top, th);

    int32_t out_h = line_h - DIGIT_SHRINK_PX;
    int32_t out_w = w * out_h / line_h;
    int32_t gx = (w - out_w) / 2;
    int32_t gy = label_y + DIGIT_SHRINK_PX / 2;

    blit_glyph_scaled(db->data, db->header.stride, w, half_h,
                      glyph, glyph_stride, w, line_h,
                      gx, gy + TEXT_SHADOW_OFS, out_w, out_h,
                      lv_color_to_u16(CLK_TEXT_SHADOW), 150);
    blit_glyph_scaled(db->data, db->header.stride, w, half_h,
                      glyph, glyph_stride, w, line_h,
                      gx, gy, out_w, out_h,
                      lv_color_to_u16(lv_color_hex(th->text)), 255);

    round_card_corners(db->data, db->header.stride, w, half_h,
                       CARD_RADIUS, is_top, CLK_BG);

    *out_dsc = *lv_canvas_get_image(canvas);
    *out_mem = buf;
    return 0;
}

static int32_t digit_base_y(const lv_font_t *font, int32_t h)
{
    return (h - lv_font_get_line_height(font)) / 2 + s_text_y_offset;
}

static int rebake_digit(lv_obj_t *parent, const lv_font_t *font,
                        const flip_theme_t *th, int val)
{
    int32_t w = s_card_w, h = s_card_h, half_h = h / 2;
    int32_t line_h = lv_font_get_line_height(font);
    int32_t base_y = digit_base_y(font, h);

    lv_obj_t *canvas = lv_canvas_create(parent);
    if (!canvas) {
        return -1;
    }
    lv_obj_add_flag(canvas, LV_OBJ_FLAG_HIDDEN);

    uint8_t *glyph_mem = NULL;
    uint32_t glyph_stride = 0;
    const uint8_t *glyph = render_glyph_argb(canvas, font, val, w, line_h,
                                             &glyph_mem, &glyph_stride);
    if (!glyph) {
        lv_obj_delete(canvas);
        return -1;
    }

    uint8_t *mem[2] = { NULL, NULL };
    lv_image_dsc_t dsc[2];
    int rc = render_digit_half(canvas, th, glyph, glyph_stride, 1, w, half_h,
                               base_y, line_h, &mem[BMP_TOP], &dsc[BMP_TOP]);
    if (rc == 0) {
        rc = render_digit_half(canvas, th, glyph, glyph_stride, 0, w, half_h,
                               base_y - half_h, line_h, &mem[BMP_BOT], &dsc[BMP_BOT]);
    }
    free(glyph_mem);
    lv_obj_delete(canvas);

    if (rc != 0) {
        free(mem[BMP_TOP]);
        free(mem[BMP_BOT]);
        return -1;
    }

    for (int i = 0; i < 2; i++) {
        lv_image_cache_drop(&s_bmp_dsc[val][i]);
        free(s_bmp_mem[val][i]);
        s_bmp_mem[val][i] = mem[i];
        s_bmp_dsc[val][i] = dsc[i];
    }
    return 0;
}

static int build_digit_bitmaps(lv_obj_t *parent, const lv_font_t *font, int theme_idx)
{
    int32_t w = s_card_w, h = s_card_h;

    if (s_bmp_ready && s_bmp_card_w == w && s_bmp_card_h == h
        && s_bmp_theme == theme_idx) {
        return 0;
    }
    free_digit_bitmaps();

    const flip_theme_t *th = theme_at(theme_idx);
    uint32_t t0 = lv_tick_get();
    int fail = 0;
    for (int v = 0; v < BMP_CNT; v++) {
        if (rebake_digit(parent, font, th, v) != 0) {
            fail = 1;
            break;
        }
    }
    if (fail) {
        free_digit_bitmaps();
        return -1;
    }

    s_bmp_card_w = w;
    s_bmp_card_h = h;
    s_bmp_theme  = theme_idx;
    s_bmp_ready  = 1;
    FCLK_LOG(" 半页位图烘焙完成:20 张 %dx%d RGB565,共 %u KB,主题「%s」,耗时 %u ms",
             (int)w, (int)(h / 2),
             (unsigned)((size_t)lv_draw_buf_width_to_stride((uint32_t)w, LV_COLOR_FORMAT_RGB565)
                        * (h / 2) * 20 / 1024),
             th->name, (unsigned)(lv_tick_get() - t0));
    return 0;
}

static void flap_set_src(lv_obj_t *img, int val, int is_top, int32_t w, int32_t half_h)
{
    if (val < 0 || val > 9) {
        return;
    }
    lv_image_set_src(img, &s_bmp_dsc[val][is_top ? BMP_TOP : BMP_BOT]);

    lv_image_set_pivot(img, w / 2, is_top ? half_h : 0);
}

static int32_t anim_path_ease_in_cubic(const lv_anim_t *a)
{
    int32_t t = lv_map(a->act_time, 0, a->duration, 0, 1024);
    long long step = ((long long)t * t * t) >> 20;
    return lv_map((int32_t)step, 0, 1024, a->start_value, a->end_value);
}

static void anim_scale_y_cb(void *var, int32_t v)
{

    lv_image_set_scale_y((lv_obj_t *)var, (uint32_t)v);
}

static void anim_recolor_opa_cb(void *var, int32_t v)
{
    lv_obj_set_style_image_recolor_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void colon_blink_cb(lv_timer_t *t)
{
    struct flip_clock *c = (struct flip_clock *)lv_timer_get_user_data(t);
    if (!c || !c->root || !c->visible) {
        return;
    }
    c->colon_on = !c->colon_on;
    lv_opa_t opa = c->colon_on ? LV_OPA_COVER : COLON_OPA_LOW;
    for (int i = 0; i < c->colon_dot_cnt; i++) {
        lv_obj_set_style_bg_opa(c->colon_dot[i], opa, 0);
    }
}

static void anim_top_done_cb(lv_anim_t *a)
{
    flip_digit_t *d = (flip_digit_t *)lv_anim_get_user_data(a);
    if (!d) {
        return;
    }

    flap_set_src(d->top_bg, d->current_val, 1, s_card_w, s_card_h / 2);
    lv_obj_add_flag(d->top_flap, LV_OBJ_FLAG_HIDDEN);
}

static void anim_bot_start_cb(lv_anim_t *a)
{
    flip_digit_t *d = (flip_digit_t *)lv_anim_get_user_data(a);
    if (!d) {
        return;
    }
    lv_obj_clear_flag(d->bot_flap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(d->bot_flap);
}

static void anim_bot_done_cb(lv_anim_t *a)
{
    flip_digit_t *d = (flip_digit_t *)lv_anim_get_user_data(a);
    if (!d) {
        return;
    }
    int32_t half_h = s_card_h / 2;
    flap_set_src(d->top_bg, d->current_val, 1, s_card_w, half_h);
    flap_set_src(d->bot_bg, d->current_val, 0, s_card_w, half_h);
    lv_obj_add_flag(d->top_flap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(d->bot_flap, LV_OBJ_FLAG_HIDDEN);

    lv_obj_set_style_image_recolor_opa(d->top_flap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_image_recolor_opa(d->bot_flap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(d->split_highlight, LV_OPA_TRANSP, 0);
    d->animating = 0;
}

static int flip_digit_init(flip_digit_t *d, lv_obj_t *parent,
                           int32_t w, int32_t h, const lv_font_t *font)
{
    memset(d, 0, sizeof(*d));
    d->current_val = 0;

    d->cont = lv_obj_create(parent);
    plain_obj_init(d->cont);
    lv_obj_set_size(d->cont, w, h);
    lv_obj_set_style_bg_opa(d->cont, LV_OPA_TRANSP, 0);

    lv_obj_set_style_radius(d->cont, CARD_RADIUS, 0);

    int32_t half_h = h / 2;
    (void)font;

    d->bot_bg = lv_image_create(d->cont);
    flap_set_src(d->bot_bg, 0, 0, w, half_h);
    lv_obj_align(d->bot_bg, LV_ALIGN_BOTTOM_MID, 0, 0);

    d->top_bg = lv_image_create(d->cont);
    flap_set_src(d->top_bg, 0, 1, w, half_h);
    lv_obj_align(d->top_bg, LV_ALIGN_TOP_MID, 0, 0);

    lv_obj_t *split = lv_obj_create(d->cont);
    plain_obj_init(split);
    lv_obj_set_size(split, w, SPLIT_H);
    lv_obj_set_style_bg_color(split, CLK_SPLIT_COLOR, 0);
    lv_obj_set_style_bg_opa(split, (lv_opa_t)102, 0);
    lv_obj_align(split, LV_ALIGN_CENTER, 0, 0);

    d->split_highlight = lv_obj_create(d->cont);
    plain_obj_init(d->split_highlight);
    lv_obj_set_size(d->split_highlight, w, 2);
    lv_obj_set_style_bg_color(d->split_highlight, lv_color_hex(theme_at(s_theme_idx)->accent), 0);
    lv_obj_set_style_bg_opa(d->split_highlight, LV_OPA_TRANSP, 0);
    lv_obj_align(d->split_highlight, LV_ALIGN_CENTER, 0, 0);

    d->bot_flap = lv_image_create(d->cont);
    flap_set_src(d->bot_flap, 0, 0, w, half_h);
    lv_obj_align(d->bot_flap, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_image_recolor(d->bot_flap, lv_color_black(), 0);
    lv_obj_set_style_image_recolor_opa(d->bot_flap, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(d->bot_flap, LV_OBJ_FLAG_HIDDEN);

    d->top_flap = lv_image_create(d->cont);
    flap_set_src(d->top_flap, 0, 1, w, half_h);
    lv_obj_align(d->top_flap, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_image_recolor(d->top_flap, lv_color_black(), 0);
    lv_obj_set_style_image_recolor_opa(d->top_flap, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(d->top_flap, LV_OBJ_FLAG_HIDDEN);

    return 0;
}

static void flip_digit_stop_anim(flip_digit_t *d)
{
    if (!d->cont) {
        return;
    }
    lv_anim_delete(d->top_flap, NULL);
    lv_anim_delete(d->bot_flap, NULL);
    lv_anim_delete(d->split_highlight, NULL);
    d->animating = 0;
}

static void flip_digit_set_val_no_anim(flip_digit_t *d, int val)
{
    if (!d->cont || val < 0 || val > 9) {
        return;
    }
    flip_digit_stop_anim(d);
    int32_t half_h = s_card_h / 2;
    d->current_val = val;
    flap_set_src(d->top_bg, val, 1, s_card_w, half_h);
    flap_set_src(d->bot_bg, val, 0, s_card_w, half_h);
    lv_obj_add_flag(d->top_flap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(d->bot_flap, LV_OBJ_FLAG_HIDDEN);
    lv_image_set_scale_y(d->top_flap, LV_SCALE_NONE);
    lv_image_set_scale_y(d->bot_flap, LV_SCALE_NONE);
    lv_obj_set_style_image_recolor_opa(d->top_flap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_image_recolor_opa(d->bot_flap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(d->split_highlight, LV_OPA_TRANSP, 0);
}

static void flip_digit_set_val(flip_digit_t *d, int val, uint32_t delay_ms)
{
    if (!d->cont || val < 0 || val > 9 || val == d->current_val) {
        return;
    }
    flip_digit_stop_anim(d);

    int old_val = d->current_val;
    int32_t half_h = s_card_h / 2;
    d->current_val = val;
    d->animating = 1;

    flap_set_src(d->top_bg, val, 1, s_card_w, half_h);
    flap_set_src(d->bot_bg, old_val, 0, s_card_w, half_h);

    flap_set_src(d->top_flap, old_val, 1, s_card_w, half_h);
    lv_image_set_scale_y(d->top_flap, LV_SCALE_NONE);
    lv_obj_set_style_image_recolor_opa(d->top_flap, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(d->top_flap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(d->top_flap);

    flap_set_src(d->bot_flap, val, 0, s_card_w, half_h);
    lv_image_set_scale_y(d->bot_flap, 1);
    lv_obj_set_style_image_recolor_opa(d->bot_flap, FLAP_DARK_OPA, 0);
    lv_obj_add_flag(d->bot_flap, LV_OBJ_FLAG_HIDDEN);

    uint32_t half_t = ANIM_TIME_MS / 2;

    lv_anim_t a_top;
    lv_anim_init(&a_top);
    lv_anim_set_var(&a_top, d->top_flap);
    lv_anim_set_values(&a_top, LV_SCALE_NONE, 1);
    lv_anim_set_exec_cb(&a_top, anim_scale_y_cb);
    lv_anim_set_duration(&a_top, half_t);
    lv_anim_set_delay(&a_top, delay_ms);
    lv_anim_set_user_data(&a_top, d);
    lv_anim_set_completed_cb(&a_top, anim_top_done_cb);
    lv_anim_set_path_cb(&a_top, anim_path_ease_in_cubic);
    lv_anim_start(&a_top);

    lv_anim_t a_top_ov;
    lv_anim_init(&a_top_ov);
    lv_anim_set_var(&a_top_ov, d->top_flap);
    lv_anim_set_values(&a_top_ov, LV_OPA_TRANSP, FLAP_DARK_OPA);
    lv_anim_set_exec_cb(&a_top_ov, anim_recolor_opa_cb);
    lv_anim_set_duration(&a_top_ov, half_t);
    lv_anim_set_delay(&a_top_ov, delay_ms);
    lv_anim_set_path_cb(&a_top_ov, lv_anim_path_ease_in);
    lv_anim_start(&a_top_ov);

    lv_anim_t a_bot;
    lv_anim_init(&a_bot);
    lv_anim_set_var(&a_bot, d->bot_flap);
    lv_anim_set_values(&a_bot, 1, LV_SCALE_NONE);
    lv_anim_set_exec_cb(&a_bot, anim_scale_y_cb);
    lv_anim_set_duration(&a_bot, half_t);
    lv_anim_set_delay(&a_bot, delay_ms + half_t);
    lv_anim_set_user_data(&a_bot, d);
    lv_anim_set_start_cb(&a_bot, anim_bot_start_cb);
    lv_anim_set_completed_cb(&a_bot, anim_bot_done_cb);
    lv_anim_set_path_cb(&a_bot, lv_anim_path_overshoot);
    lv_anim_start(&a_bot);

    lv_anim_t a_bot_ov;
    lv_anim_init(&a_bot_ov);
    lv_anim_set_var(&a_bot_ov, d->bot_flap);
    lv_anim_set_values(&a_bot_ov, FLAP_DARK_OPA, LV_OPA_TRANSP);
    lv_anim_set_exec_cb(&a_bot_ov, anim_recolor_opa_cb);
    lv_anim_set_duration(&a_bot_ov, half_t);
    lv_anim_set_delay(&a_bot_ov, delay_ms + half_t);
    lv_anim_set_path_cb(&a_bot_ov, lv_anim_path_ease_out);
    lv_anim_start(&a_bot_ov);

}

static struct flip_clock *s_popup_owner;
static lv_obj_t *s_popup, *s_popup_card, *s_popup_title, *s_popup_value, *s_popup_slider;
static lv_obj_t *s_popup_close;
/* 黄历弹窗：当前显示的是哪一天（y*10000+m*100+d），0 表示当前不是黄历弹窗；
   异步取数回来时用它判断用户是不是已经切到别的日期/关掉弹窗了。
   遮罩和卡片建一次就不动，结果回来只换 sub/body 这两块，省掉一次全屏重绘。 */
static uint32_t s_almanac_key;
static lv_obj_t *s_almanac_sub;
static lv_obj_t *s_almanac_body;
static lv_obj_t *s_theme_buttons[3];
static lv_obj_t *s_last_btn_ico;
static flip_action_t s_popup_kind;
static weather_info_t s_last_weather;
static calendar_info_t s_last_calendar;
static lv_obj_t *s_rem_list;
static lv_timer_t *s_rem_poll;
static uint32_t s_rem_sig = UINT32_MAX;
static char s_rem_shown[8][XZ_REM_TEXT_MAX];
static bool s_rem_alert;
static void popup_close(void) {
    s_notice_popup = false;
    if (s_rem_poll) { lv_timer_delete(s_rem_poll); s_rem_poll = NULL; }
    s_rem_list = NULL;
    s_rem_sig = UINT32_MAX;
    if (s_rem_alert) { s_rem_alert = false; xiaozhi_reminder_alarm_stop(); }
    s_almanac_sub = NULL;
    s_almanac_body = NULL;
    s_almanac_key = 0;
    if (s_popup) lv_obj_delete(s_popup);
    s_popup = s_popup_card = s_popup_title = s_popup_value = s_popup_slider = NULL;
    s_popup_close = NULL;
    memset(s_theme_buttons, 0, sizeof(s_theme_buttons));
}
static void popup_close_cb(lv_event_t *e) {
    if (lv_event_get_target(e) == lv_event_get_current_target(e)) popup_close();
}
static void popup_apply_theme(const flip_theme_t *th) {
    if (!s_popup_card) return;
    lv_obj_set_style_bg_color(s_popup_card, lv_color_hex(th->face_bot), 0);
    lv_obj_set_style_text_color(s_popup_card, lv_color_hex(th->text), 0);
    if (s_popup_close) {
        lv_obj_set_style_bg_color(s_popup_close, lv_color_hex(th->edge_lo), 0);
        lv_obj_set_style_text_color(s_popup_close, lv_color_hex(th->accent), 0);
    }
    if (s_popup_slider) {
        lv_obj_set_style_bg_color(s_popup_slider, lv_color_hex(th->accent), LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(s_popup_slider, lv_color_hex(th->accent), LV_PART_KNOB);
    }
    for (int i = 0; i < 3; ++i) if (s_theme_buttons[i]) {
        lv_obj_set_style_bg_color(s_theme_buttons[i], lv_color_hex(i == s_theme_idx ? th->accent : th->edge_lo), 0);
        lv_obj_set_style_text_color(s_theme_buttons[i], lv_color_hex(i == s_theme_idx ? CLK_BG_HEX : th->text), 0);
    }
}
// 📅 黄历弹窗：铺满 1280x452 横屏。上面一行日期，中间宜/忌两张分色卡片，
//    下面按「四格速览 → 星宿/节气 → 吉神 → 凶煞 → 彭祖」分区排开。
//    宜/忌与下面这些明细都来自 HTTP 黄历接口（见 weather_service.c 的 fetch_almanac），
//    MQTT 的 "time" 报文只有公历/农历/干支，不含这些。
/* 屏幕 1280x452，弹窗按一屏排满：左右各留 20，上下各留 10 */
#define ALM_CARD_W   1240
#define ALM_CARD_H   432
#define ALM_HEAD_H   56      /* 标题 + 日期行 + 关闭按钮那一条 */
#define ALM_BODY_X   20
#define ALM_BODY_W   1200
#define ALM_BODY_H   (ALM_CARD_H - ALM_HEAD_H - 10)
#define ALM_TIP_H    136     /* 宜/忌卡片高度：够放三行正文 */
#define ALM_LINE_H   30      /* 25px 中文字体的行高，开机自检打过 line_height=30 */
#define ALM_LINE_SP  6
#define ALM_ROW_H    36      /* 明细行间距 */
#define ALM_NAME_W   62      /* 「值神」两个汉字约 50px，再留点间距 */

// 一行「名称 + 值」：名称用次要色，值用正文色，靠颜色分层次（本工程只有一号中文字体）
static void almanac_add_field(lv_obj_t *parent, int32_t x, int32_t y,
                              int32_t w, const char *name, const char *value,
                              const flip_theme_t *th) {
    if (!value || !*value) return;      /* 没数据就整行不画，不留占位横杠 */
    lv_obj_t *key = lv_label_create(parent);
    lv_obj_set_style_text_color(key, lv_color_hex(th->subtext), 0);
    lv_label_set_text(key, name);
    lv_obj_set_pos(key, x, y);

    lv_obj_t *val = lv_label_create(parent);
    /* 固定一行高 + LONG_DOT：值再长也只占一行，绝不会把下面的行顶出卡片 */
    lv_obj_set_size(val, w - ALM_NAME_W, ALM_LINE_H);
    lv_label_set_long_mode(val, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(val, lv_color_hex(th->text), 0);
    lv_label_set_text(val, value);
    lv_obj_set_pos(val, x + ALM_NAME_W, y);
}

// 宜/忌卡片：左边一个实心色块写「宜」或「忌」，右边正文自动换行，最多三行
static void almanac_add_card(lv_obj_t *parent, int32_t x, int32_t y,
                             int32_t w, int32_t h, const char *chip,
                             const char *text, uint32_t chip_bg,
                             uint32_t chip_fg, const flip_theme_t *th) {
    lv_obj_t *card = lv_obj_create(parent);
    plain_obj_init(card);
    lv_obj_set_size(card, w, h);
    lv_obj_set_pos(card, x, y);
    lv_obj_set_style_radius(card, 14, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(th->edge_lo), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(card, 14, 0);

    lv_obj_t *tag = lv_obj_create(card);
    plain_obj_init(tag);
    lv_obj_set_size(tag, 46, 46);
    lv_obj_align(tag, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_radius(tag, 10, 0);
    lv_obj_set_style_bg_color(tag, lv_color_hex(chip_bg), 0);
    lv_obj_set_style_bg_opa(tag, LV_OPA_COVER, 0);
    lv_obj_t *tag_label = lv_label_create(tag);
    lv_obj_set_style_text_color(tag_label, lv_color_hex(chip_fg), 0);
    lv_label_set_text(tag_label, chip);
    lv_obj_center(tag_label);

    /* 宜/忌 缓冲各 192 字节（最多 64 个汉字），不限高的话能排到四五行冲出卡片；
       这里把高度写死成三行 + LONG_DOT，超出部分自动收成省略号。 */
    lv_obj_t *body = lv_label_create(card);
    lv_obj_set_size(body, w - 28 - 60, ALM_LINE_H * 3 + ALM_LINE_SP * 2);
    lv_label_set_long_mode(body, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_line_space(body, ALM_LINE_SP, 0);
    lv_obj_set_style_text_color(body, lv_color_hex(th->text), 0);
    lv_label_set_text(body, (text && *text) ? text : "暂无数据");
    lv_obj_align(body, LV_ALIGN_TOP_LEFT, 60, 4);
}

static void popup_base(const char *title);

#define ALM_KEY(y, m, d) ((uint32_t)(y) * 10000u + (uint32_t)(m) * 100u + (uint32_t)(d))

/* 只重建内容区，遮罩和卡片保持不动。cal 为 NULL 表示「正在取」 */
static void almanac_fill(const calendar_info_t *cal) {
    if (!s_almanac_body || !s_almanac_sub) return;
    const int64_t fill_start_us = esp_timer_get_time();
    const flip_theme_t *th = theme_at(s_theme_idx);

    lv_obj_clean(s_almanac_body);

    if (!cal) {
        lv_label_set_text(s_almanac_sub, "");
        lv_obj_t *hint = lv_label_create(s_almanac_body);
        lv_obj_set_style_text_color(hint, lv_color_hex(th->subtext), 0);
        lv_label_set_text(hint, "正在获取黄历…");
        lv_obj_center(hint);
        return;
    }

    /* 标题右边跟一行公历+星期+农历+干支，别都塞进标题里挤成一坨 */
    /* 31+2+31+2+6(农历)+63+2+63+1 = 201，缓冲小于这个数 -Werror=format-truncation 会直接拦 */
    char date_line[256];
    snprintf(date_line, sizeof(date_line), "%.31s  %.31s  农历%.63s  %.63s",
             cal->date_str, cal->weekday_str, cal->lunar_str, cal->chinese_year);
    lv_label_set_text(s_almanac_sub, date_line);

    lv_obj_t *body = s_almanac_body;
    if (!cal->valid) {
        lv_obj_t *hint = lv_label_create(body);
        lv_obj_set_style_text_color(hint, lv_color_hex(th->subtext), 0);
        lv_label_set_text(hint, "这一天的黄历没取到，检查网络后重新点一次");
        lv_obj_center(hint);
        return;
    }

    /* 宜用强调色，忌用次要色压下去，一眼能分清；两张各占一半宽 */
    const int32_t tip_w = (ALM_BODY_W - 20) / 2;
    almanac_add_card(body, 0, 0, tip_w, ALM_TIP_H, "宜", cal->suitable,
                     th->accent, CLK_BG_HEX, th);
    almanac_add_card(body, tip_w + 20, 0, tip_w, ALM_TIP_H, "忌", cal->taboo,
                     th->subtext, CLK_BG_HEX, th);

    /* 四格速览：短字段并排，一行看完 */
    const int32_t quad_w = ALM_BODY_W / 4;
    int32_t y = ALM_TIP_H + 12;
    almanac_add_field(body, quad_w * 0, y, quad_w, "值神", cal->zhishen, th);
    almanac_add_field(body, quad_w * 1, y, quad_w, "建除", cal->jianchu, th);
    almanac_add_field(body, quad_w * 2, y, quad_w, "冲煞", cal->chongsha, th);
    almanac_add_field(body, quad_w * 3, y, quad_w, "五行", cal->wuxing, th);

    /* 长字段各占一整行（1200px 约 45 个汉字，而这些字段缓冲最多 96 字节 = 32 个汉字，
       所以实际不会被省略号截掉） */
    y += ALM_ROW_H;
    almanac_add_field(body,   0, y, 300,  "星宿", cal->xingxiu, th);
    almanac_add_field(body, 300, y, 900,  "节气", cal->jieqi,   th);
    y += ALM_ROW_H;
    almanac_add_field(body,   0, y, ALM_BODY_W, "神位", cal->shenwei,  th);
    y += ALM_ROW_H;
    almanac_add_field(body,   0, y, ALM_BODY_W, "吉神", cal->jishen,   th);
    y += ALM_ROW_H;
    almanac_add_field(body,   0, y, ALM_BODY_W, "凶煞", cal->xiongsha, th);
    y += ALM_ROW_H;
    almanac_add_field(body,   0, y, ALM_BODY_W, "彭祖", cal->pengzu,   th);
    /* 最后一行底边 = 136+12+36*5+30 = 358，body 高 366，装得下不会溢出 */
    ESP_LOGI("FLIP", "📅 黄历内容区耗时 %lld ms",
             (long long)((esp_timer_get_time() - fill_start_us) / 1000));
}

/* 从头建整个弹窗（遮罩 + 卡片 + 表头 + 内容区） */
static void almanac_render(const calendar_info_t *cal) {
    const int64_t build_start_us = esp_timer_get_time();
    s_almanac_sub = NULL;
    s_almanac_body = NULL;
    popup_base("黄历");
    if (!s_popup_card) return;

    /* 这个弹窗内容远多于音量条，单独铺满横屏 */
    lv_obj_set_size(s_popup_card, ALM_CARD_W, ALM_CARD_H);
    lv_obj_center(s_popup_card);
    /* 1240x432 的卡片已经盖住 1280x452 的 96%，遮罩只剩 20px 的边框还看得见。
       半透明遮罩要对整屏 578K 个 RGB888 像素做 alpha 混合，是这个弹窗弹出来
       最慢的一步；这里换成不透明，观感几乎没差别，省掉一整轮全屏混合。 */
    lv_obj_set_style_bg_opa(s_popup, LV_OPA_COVER, 0);

    /* 表头那行日期建一次，之后刷新只 set_text */
    s_almanac_sub = lv_label_create(s_popup_card);
    lv_obj_set_size(s_almanac_sub, ALM_CARD_W - 100 - 110, ALM_LINE_H);
    lv_label_set_long_mode(s_almanac_sub, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(s_almanac_sub, lv_color_hex(theme_at(s_theme_idx)->subtext), 0);
    lv_label_set_text(s_almanac_sub, "");
    lv_obj_align(s_almanac_sub, LV_ALIGN_TOP_LEFT, 100, 14);

    s_almanac_body = lv_obj_create(s_popup_card);
    plain_obj_init(s_almanac_body);
    lv_obj_set_size(s_almanac_body, ALM_BODY_W, ALM_BODY_H);
    lv_obj_align(s_almanac_body, LV_ALIGN_TOP_LEFT, ALM_BODY_X, ALM_HEAD_H);
    lv_obj_set_style_bg_opa(s_almanac_body, LV_OPA_TRANSP, 0);

    almanac_fill(cal);
    ESP_LOGI("FLIP", "📅 黄历弹窗整体建控件耗时 %lld ms",
             (long long)((esp_timer_get_time() - build_start_us) / 1000));
}

/* 异步取数回来后回到 LVGL 线程重画。参数是 malloc 出来的一份拷贝，用完释放。 */
typedef struct {
    uint32_t key;
    calendar_info_t info;
} almanac_async_result_t;

static void almanac_async_apply(void *param) {
    almanac_async_result_t *res = (almanac_async_result_t *)param;
    /* 用户可能已经关掉弹窗或换了日期，那就别覆盖现在屏幕上的内容 */
    if (s_popup && s_almanac_key == res->key) {
        /* 壳还在，只换内容区：省掉一次遮罩+卡片的重建和随之而来的全屏重绘 */
        almanac_fill(&res->info);
    }
    free(res);
}

static void almanac_async_done(bool ok, const calendar_info_t *info, void *ctx) {
    almanac_async_result_t *res = malloc(sizeof(*res));
    if (!res) return;
    res->key = (uint32_t)(uintptr_t)ctx;
    res->info = *info;
    res->info.valid = ok;
    /* ⚠️ 这里跑在 weather_service 的工作任务上，不能直接动 LVGL，
       lv_async_call 会把回调挪到 LVGL 任务里执行 */
    lv_async_call(almanac_async_apply, res);
}

/* 打开某一天的黄历：今天直接用缓存，其它日期现取 */
static void almanac_open(int year, int month, int day) {
    struct clock_time now;
    const bool is_today = !clock_read_rtc(&now) && now.year == (uint32_t)year &&
                          now.month == (uint32_t)month && now.day == (uint32_t)day;

    s_almanac_key = ALM_KEY(year, month, day);
    if (is_today && s_last_calendar.valid) {
        almanac_render(&s_last_calendar);
        return;
    }

    almanac_render(NULL);   /* 先显示「正在获取黄历…」 */
    if (weather_service_fetch_almanac_async(year, month, day, almanac_async_done,
                                            (void *)(uintptr_t)s_almanac_key) != ESP_OK) {
        calendar_info_t empty = {0};
        almanac_render(&empty);
    }
}

static void cal_panel_click_cb(lv_event_t *e) {
    (void)e;
    struct clock_time now;
    if (clock_read_rtc(&now) || !now.year) {
        ESP_LOGW("FLIP", "📅 系统时间未校准，无法确定今天是哪天");
        return;
    }
    ESP_LOGI("FLIP", "📅 点击日历 -> 今天的黄历 (宜=%d 字节, 忌=%d 字节)",
             (int)strlen(s_last_calendar.suitable), (int)strlen(s_last_calendar.taboo));
    almanac_open((int)now.year, (int)now.month, (int)now.day);
}

static void popup_base(const char *title) {
    popup_close();
    s_popup = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_popup);
    lv_obj_set_size(s_popup, LV_PCT(100), LV_PCT(100));
    /* ⚠️ lv_obj_create 默认带 LV_OBJ_FLAG_SCROLLABLE，遮罩层和卡片都得显式关掉。
       不关的话内容一超出卡片就能用手指把整块拖走——「有的弹窗能滑有的不能」
       就是这么来的（能滑的那几个只是内容刚好溢出了）。弹窗一律一屏排满，不滚动。 */
    lv_obj_clear_flag(s_popup, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_popup, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_color(s_popup, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_popup, LV_OPA_70, 0);
    lv_obj_add_flag(s_popup, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_popup, popup_close_cb, LV_EVENT_CLICKED, NULL);
    s_popup_card = lv_obj_create(s_popup);
    lv_obj_set_size(s_popup_card, 620, 330);
    lv_obj_center(s_popup_card);
    lv_obj_clear_flag(s_popup_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_popup_card, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_border_width(s_popup_card, 0, 0);
    lv_obj_set_style_radius(s_popup_card, 24, 0);
    /* ⚠️ lv_obj_create 会带上默认主题的内边距，而子控件的 set_pos/align 都是相对
       「内容区」而不是卡片边框算的。不清零的话我写的 x/y 全部被整体推一段：
       黄历里 body 宽 1200 放在 x=20，右边就被挤出内容区（忌那张卡贴到最右、
       宜这边左侧空一大块），就是这么来的。顺手把阴影也关掉——1240x432 的
       大面积阴影模糊很费时间，弹窗又不需要它。 */
    lv_obj_set_style_pad_all(s_popup_card, 0, 0);
    lv_obj_set_style_shadow_width(s_popup_card, 0, 0);
    lv_obj_set_style_text_font(s_popup_card, small_font(), 0);
    s_popup_title = lv_label_create(s_popup_card);
    lv_label_set_text(s_popup_title, title);
    lv_obj_align(s_popup_title, LV_ALIGN_TOP_LEFT, 20, 14);
    lv_obj_t *close = lv_button_create(s_popup_card);
    s_popup_close = close;
    lv_obj_set_style_shadow_width(close, 0, 0);
    lv_obj_set_size(close, 86, 42);
    lv_obj_align(close, LV_ALIGN_TOP_RIGHT, -16, 12);
    lv_obj_add_event_cb(close, popup_close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *label = lv_label_create(close);
    lv_label_set_text(label, "关闭"); lv_obj_center(label);
    popup_apply_theme(theme_at(s_theme_idx));
}
#include "reminder_ui.inc"

static void slider_cb(lv_event_t *e) {
    int value = lv_slider_get_value(lv_event_get_target(e));
    if (s_popup_kind == FLIP_ACTION_VOLUME) s_volume = value;
    else s_brightness = value;
    lv_label_set_text_fmt(s_popup_value, "%d%%", value);
    if (s_action_cb) s_action_cb(s_popup_kind, value);
}
static void theme_cb(lv_event_t *e) {
    flip_clock_set_theme(s_popup_owner, (int)(intptr_t)lv_event_get_user_data(e));
}
static void popup_open(flip_action_t kind) {
    s_popup_kind = kind;
    const bool is_volume = kind == FLIP_ACTION_VOLUME;
    popup_base(is_volume ? "音量" : "亮度与主题");
    if (is_volume) {
        /* 宽度和亮度框保持一致（620），只收高：
           音量框底部没有亮度框那排主题按钮，
           内容到滑杆底边 y=140 就结束了，再留 30 边距。 */
        lv_obj_set_height(s_popup_card, 170);
        lv_obj_center(s_popup_card);
    }
    s_popup_value = lv_label_create(s_popup_card);
    lv_label_set_text_fmt(s_popup_value, "%d%%", is_volume ? s_volume : s_brightness);
    lv_obj_align(s_popup_value, LV_ALIGN_TOP_MID, 0, 70);
    s_popup_slider = lv_slider_create(s_popup_card);
    lv_obj_set_size(s_popup_slider, 500, 12);
    lv_obj_align(s_popup_slider, LV_ALIGN_TOP_MID, 0, 128);
    lv_slider_set_range(s_popup_slider, is_volume ? 0 : 10, 100);
    lv_slider_set_value(s_popup_slider, is_volume ? s_volume : s_brightness, LV_ANIM_OFF);
    lv_obj_add_event_cb(s_popup_slider, slider_cb, LV_EVENT_VALUE_CHANGED, NULL);
    if (kind == FLIP_ACTION_BRIGHTNESS) for (int i = 0; i < 3; ++i) {
        lv_obj_t *btn = lv_button_create(s_popup_card);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        s_theme_buttons[i] = btn;
        lv_obj_set_size(btn, 160, 52);
        lv_obj_align(btn, LV_ALIGN_BOTTOM_LEFT, 20 + 180 * i, -20);
        lv_obj_add_event_cb(btn, theme_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *label = lv_label_create(btn);
        lv_label_set_text(label, s_themes[i].name); lv_obj_center(label);
    }
    popup_apply_theme(theme_at(s_theme_idx));
}
static void btn_vol_cb(lv_event_t *e) { (void)e; popup_open(FLIP_ACTION_VOLUME); }
static void btn_bright_cb(lv_event_t *e) { (void)e; popup_open(FLIP_ACTION_BRIGHTNESS); }
static void btn_mic_cb(lv_event_t *e) {
    (void)e; if (s_action_cb) s_action_cb(FLIP_ACTION_CHAT, 0);
}
void flip_clock_show_notice_details(void) {
    if (!s_notice_title_text[0]) return;
    popup_base(s_notice_title_text);
    s_notice_popup = true;
    lv_obj_set_size(s_popup_card, 620, 300);
    lv_obj_center(s_popup_card);
    lv_obj_t *content = lv_obj_create(s_popup_card);
    lv_obj_remove_style_all(content);
    lv_obj_set_size(content, 580, 204);
    lv_obj_set_pos(content, 20, 76);
    lv_obj_set_scroll_dir(content, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(content, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_t *body = lv_label_create(content);
    lv_obj_set_width(body, 560);
    lv_obj_set_style_text_font(body, small_font(), 0);
    lv_obj_set_style_text_color(body, lv_color_hex(theme_at(s_theme_idx)->text), 0);
    lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
    lv_label_set_text(body, s_notice_detail_text);
    lv_obj_set_pos(body, 10, 0);
}

static void notice_icon_cb(lv_event_t *e) {
    (void)e;
    flip_clock_show_notice_details();
}

static void copy_notice_text(char *dst, size_t capacity, const char *src) {
    size_t len = strlen(src);
    if (len >= capacity) {
        len = capacity - 1;
        while (len && ((unsigned char)src[len] & 0xc0) == 0x80) --len;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

void flip_clock_set_notice(const char *title, const char *detail) {
    title = title ? title : "";
    detail = detail ? detail : "";
    char next_title[sizeof(s_notice_title_text)], next_detail[sizeof(s_notice_detail_text)];
    copy_notice_text(next_title, sizeof(next_title), title);
    copy_notice_text(next_detail, sizeof(next_detail), detail);
    if (strcmp(s_notice_title_text, next_title) == 0 && strcmp(s_notice_detail_text, next_detail) == 0) return;
    if (s_notice_popup) popup_close();
    strcpy(s_notice_title_text, next_title);
    strcpy(s_notice_detail_text, next_detail);
    if (!s_notice_bar) return;
    lv_label_set_text(s_notice_title, s_notice_title_text);
    char line[sizeof(s_notice_detail_text)];
    memcpy(line, s_notice_detail_text, sizeof(line));
    for (char *p = line; *p; ++p) if (*p == '\r' || *p == '\n') *p = ' ';
    lv_label_set_text(s_notice_detail, line);
    if (s_notice_title_text[0]) lv_obj_remove_flag(s_notice_bar, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_notice_bar, LV_OBJ_FLAG_HIDDEN);
}

static void wifi_icon_cb(lv_event_t *e) {
    (void)e; if (s_action_cb) s_action_cb(FLIP_ACTION_WIFI, 0);
}
static void build_status_icons(struct flip_clock *c) {
    for (int i = 0; i < 4; ++i) {
        c->wifi_bar[i] = lv_obj_create(c->cal_panel);
        plain_obj_init(c->wifi_bar[i]);
        lv_obj_set_size(c->wifi_bar[i], 8, 8 + 6 * i);
        lv_obj_align(c->wifi_bar[i], LV_ALIGN_TOP_RIGHT, -12 * (3 - i) - 24, 44 - 8 - 6 * i);
        lv_obj_set_style_bg_opa(c->wifi_bar[i], LV_OPA_COVER, 0);
        lv_obj_set_style_radius(c->wifi_bar[i], 2, 0);
    }
    s_wifi_status = lv_label_create(c->cal_panel);
    lv_obj_set_style_text_font(s_wifi_status, small_font(), 0);
    lv_obj_align(s_wifi_status, LV_ALIGN_TOP_RIGHT, -92, 15);
    c->wifi_hit = lv_obj_create(c->cal_panel);
    plain_obj_init(c->wifi_hit);
    lv_obj_set_size(c->wifi_hit, 96, 54);
    lv_obj_align(c->wifi_hit, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_flag(c->wifi_hit, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(c->wifi_hit, wifi_icon_cb, LV_EVENT_CLICKED, NULL);
    s_notice_bar = lv_obj_create(c->root);
    plain_obj_init(s_notice_bar);
    lv_obj_set_size(s_notice_bar, 440, 60);
    lv_obj_align(s_notice_bar, LV_ALIGN_TOP_RIGHT, -116, 4);
    lv_obj_set_style_bg_opa(s_notice_bar, LV_OPA_50, 0);
    lv_obj_set_style_radius(s_notice_bar, 10, 0);
    lv_obj_add_flag(s_notice_bar, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_notice_bar, notice_icon_cb, LV_EVENT_CLICKED, NULL);
    s_notice_title = lv_label_create(s_notice_bar);
    s_notice_detail = lv_label_create(s_notice_bar);
    lv_obj_set_style_text_font(s_notice_title, small_font(), 0);
    lv_obj_set_style_text_font(s_notice_detail, small_font(), 0);
    lv_obj_set_width(s_notice_title, 416);
    lv_obj_set_width(s_notice_detail, 416);
    lv_label_set_long_mode(s_notice_title, LV_LABEL_LONG_DOT);
    lv_label_set_long_mode(s_notice_detail, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(s_notice_title, 12, 1);
    lv_obj_set_pos(s_notice_detail, 12, 29);
    s_notice_title_text[0] = s_notice_detail_text[0] = '\0';
    lv_label_set_text(s_notice_title, "");
    lv_label_set_text(s_notice_detail, "");
}
void flip_clock_set_wifi_level(int level) { s_wifi_level = level; }
static void refresh_status_icons(struct flip_clock *c) {
    if (c->st_wifi_level == s_wifi_level && c->st_theme == s_theme_idx) return;
    const flip_theme_t *th = theme_at(s_theme_idx);
    for (int i = 0; i < 4; ++i)
        lv_obj_set_style_bg_color(c->wifi_bar[i], lv_color_hex(i < s_wifi_level ? th->accent : th->face_bot), 0);
    lv_obj_set_style_text_color(s_wifi_status, lv_color_hex(th->subtext), 0);
    lv_obj_set_style_bg_color(s_notice_bar, lv_color_hex(th->face_top), 0);
    lv_obj_set_style_text_color(s_notice_title, lv_color_hex(th->accent), 0);
    lv_obj_set_style_text_color(s_notice_detail, lv_color_hex(th->subtext), 0);
    // 未联网时不再在右上角写“点击配网”：未配网会自动弹配网框
    // （见 axs15260_display.cc 的 ShowProvisionPopup），这里只留信号格。
    lv_label_set_text(s_wifi_status, "");
    c->st_wifi_level = s_wifi_level; c->st_theme = s_theme_idx;
}
static void build_top_bar(struct flip_clock *c, int32_t w)
{
    const flip_theme_t *th = theme_at(s_theme_idx);

    lv_obj_t *bar = lv_obj_create(c->root);
    plain_obj_init(bar);
    lv_obj_set_size(bar, CLOCK_ZONE_W - 60, WX_BAR_H);
    lv_obj_align(bar, LV_ALIGN_TOP_LEFT, 44, 8);
    lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
    (void)w;

    c->wx_icon = lv_image_create(bar);
    lv_image_set_src(c->wx_icon, &flip_weather_img_partly_cloudy);
    lv_obj_align(c->wx_icon, LV_ALIGN_LEFT_MID, 0, 0);

    c->wx_temp = lv_label_create(bar);
    lv_obj_set_style_text_font(c->wx_temp, small_font(), 0);

    lv_obj_set_style_text_color(c->wx_temp, lv_color_hex(th->accent), 0);
    lv_label_set_text(c->wx_temp, "--");
    lv_obj_align(c->wx_temp, LV_ALIGN_LEFT_MID, 72, 0);

    c->wx_city = lv_label_create(bar);
    lv_obj_set_style_text_font(c->wx_city, small_font(), 0);
    lv_obj_set_style_text_color(c->wx_city, lv_color_hex(th->text), 0);
    lv_label_set_text(c->wx_city, "--");
    lv_obj_align(c->wx_city, LV_ALIGN_LEFT_MID, 165, 0);

    c->wx_text = lv_label_create(bar);
    lv_obj_set_style_text_font(c->wx_text, small_font(), 0);
    lv_obj_set_style_text_color(c->wx_text, lv_color_hex(th->subtext), 0);
    lv_label_set_text(c->wx_text, "--");
    lv_obj_align(c->wx_text, LV_ALIGN_LEFT_MID, 290, 0);

    c->wx_wind = lv_label_create(c->root);
    lv_obj_add_flag(c->wx_wind, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(c->wx_wind, "");
}
static lv_obj_t *make_ctrl_btn(lv_obj_t *parent, home_icon_kind_t icon, int32_t x,
                               lv_event_cb_t cb, const flip_theme_t *th)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, RP_BTN_W, RP_BTN_H);

    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(b, LV_ALIGN_BOTTOM_LEFT, x, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);

    s_last_btn_ico = home_icon_create(b, icon,
                                      home_icon_line_color(th),
                                      home_icon_fill_color(th));
    return b;
}
static void build_ctrl_buttons(struct flip_clock *c)
{
    const flip_theme_t *th = theme_at(s_theme_idx);

    s_popup_owner = c;
    int32_t inner_w = CAL_PANEL_W - CAL_PANEL_MARGIN * 2;
    int32_t gap = (inner_w - RP_BTN_W * 3) / 4;

    c->btn_vol    = make_ctrl_btn(c->cal_panel, HOME_ICON_VOLUME,
                                  gap, btn_vol_cb, th);
    c->btn_obj[0] = c->btn_vol;
    c->btn_ico[0] = s_last_btn_ico;

    c->btn_bright = make_ctrl_btn(c->cal_panel, HOME_ICON_BRIGHTNESS,
                                  gap * 2 + RP_BTN_W, btn_bright_cb, th);
    c->btn_obj[1] = c->btn_bright;
    c->btn_ico[1] = s_last_btn_ico;

    c->btn_mic    = make_ctrl_btn(c->cal_panel, HOME_ICON_AI_CHAT,
                                  gap * 3 + RP_BTN_W * 2, btn_mic_cb, th);
    c->btn_obj[2] = c->btn_mic;
    c->btn_ico[2] = s_last_btn_ico;
}
static void build_date_bar(struct flip_clock *c, int32_t w)
{
    const flip_theme_t *th = theme_at(s_theme_idx);

    c->date_lbl = lv_label_create(c->root);
    lv_obj_set_width(c->date_lbl, CLOCK_ZONE_W - BOTTOM_TEXT_X - 16);
    lv_label_set_long_mode(c->date_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(c->date_lbl, small_font(), 0);
    lv_obj_set_style_text_color(c->date_lbl, lv_color_hex(th->subtext), 0);
    lv_label_set_text(c->date_lbl, "--");
    lv_obj_align(c->date_lbl, LV_ALIGN_BOTTOM_LEFT, BOTTOM_TEXT_X, -4);

    // 📅 黄历不再贴在时钟区左下角，改为点右侧日历弹窗显示（almanac_open）
    (void)w;
}
static lv_obj_t *create_colon(struct flip_clock *c, lv_obj_t *parent)
{
    lv_obj_t *col = lv_obj_create(parent);
    plain_obj_init(col);
    lv_obj_set_size(col, COLON_W, s_card_h);
    lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);

    for (int i = 0; i < 2; i++) {
        lv_obj_t *dot = lv_obj_create(col);
        plain_obj_init(dot);
        lv_obj_set_size(dot, DOT_SIZE, DOT_SIZE);
        lv_obj_set_style_radius(dot, DOT_SIZE / 2, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(theme_at(s_theme_idx)->text), 0);
        if (c->colon_dot_cnt < (int)(sizeof(c->colon_dot) / sizeof(c->colon_dot[0]))) {
            c->colon_dot[c->colon_dot_cnt++] = dot;
        }
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_align(dot, LV_ALIGN_CENTER, 0, i ? DOT_GAP / 2 : -DOT_GAP / 2);
    }

    c->colon_on = 1;
    if (!c->colon_timer) {
        c->colon_timer = lv_timer_create(colon_blink_cb, COLON_BLINK_MS, c);
    }
    return col;
}
static void cal_render_month(struct flip_clock *, const struct clock_time *);
static void (*s_theme_cb)(void);
void flip_clock_set_theme_changed_cb(void (*cb)(void))
{
    s_theme_cb = cb;
}
void flip_clock_get_theme_colors(flip_theme_colors_t *out)
{
    const flip_theme_t *th = theme_at(s_theme_idx);
    if (!out) {
        return;
    }
    out->bg       = CLK_BG_HEX;
    out->surface  = th->face_top;
    out->surface2 = th->face_bot;
    out->text     = th->text;
    out->subtext  = th->subtext;
    out->accent   = th->accent;
    out->name     = th->name;
}
static void apply_theme_widgets(struct flip_clock *c, const flip_theme_t *th)
{
    if (c->wx_city) {
        lv_obj_set_style_text_color(c->wx_city, lv_color_hex(th->text), 0);
    }
    if (c->wx_text) {
        lv_obj_set_style_text_color(c->wx_text, lv_color_hex(th->subtext), 0);
    }
    if (c->wx_temp) {
        lv_obj_set_style_text_color(c->wx_temp, lv_color_hex(th->accent), 0);
    }
    if (c->wx_wind) {
        lv_obj_set_style_text_color(c->wx_wind, lv_color_hex(th->subtext), 0);
    }
    if (c->date_lbl) {
        lv_obj_set_style_text_color(c->date_lbl, lv_color_hex(th->subtext), 0);
    }
    for (int i = 0; i < c->colon_dot_cnt; i++) {
        lv_obj_set_style_bg_color(c->colon_dot[i], lv_color_hex(th->text), 0);
    }
    for (int i = 0; i < DIGIT_COUNT; i++) {
        if (c->digits[i].split_highlight) {
            lv_obj_set_style_bg_color(c->digits[i].split_highlight,
                                      lv_color_hex(th->accent), 0);
        }
    }

    for (int i = 0; i < 7; i++) {
        if (c->cal_wd[i]) {
            lv_obj_set_style_text_color(c->cal_wd[i], lv_color_hex(th->subtext), 0);
        }
    }
    for (int i = 0; i < 3; i++) {
        if (c->btn_obj[i]) {
            lv_obj_set_style_bg_color(c->btn_obj[i], lv_color_hex(th->edge_lo), 0);
            lv_obj_set_style_border_color(c->btn_obj[i], lv_color_hex(th->edge_hi), 0);
        }
        if (c->btn_ico[i]) {
            home_icon_set_palette(c->btn_ico[i],
                                  home_icon_line_color(th),
                                  home_icon_fill_color(th));
        }
    }

    c->st_rem_cnt = -2;

    if (c->ico_batt) {
        lv_obj_set_style_border_color(c->ico_batt, lv_color_hex(th->subtext), 0);
    }
    if (c->batt_cap) {
        lv_obj_set_style_bg_color(c->batt_cap, lv_color_hex(th->subtext), 0);
    }
    if (c->lbl_batt) {
        lv_obj_set_style_text_color(c->lbl_batt, lv_color_hex(th->subtext), 0);
    }
    refresh_status_icons(c);

    popup_apply_theme(th);

    {
        struct clock_time st;
        if (clock_read_rtc(&st) != 0) {
            memset(&st, 0, sizeof(st));
            st.year = 0;
            st.month = 1;
            st.day = 0;
        }
        cal_render_month(c, &st);
    }

    if (s_theme_cb) {
        s_theme_cb();
    }
}
static void rebake_step_cb(lv_timer_t *t)
{
    struct flip_clock *c = (struct flip_clock *)lv_timer_get_user_data(t);
    if (!c || !c->root || c->rebake_val < 0) {
        lv_timer_pause(t);
        return;
    }

    const flip_theme_t *th = theme_at(c->rebake_theme);
    int v = c->rebake_val;

    if (rebake_digit(c->root, &lv_font_segoeui_260, th, v) == 0) {

        for (int i = 0; i < DIGIT_COUNT; i++) {
            if (c->digits[i].current_val == v && c->digits[i].cont) {
                lv_obj_invalidate(c->digits[i].cont);
            }
        }
    }

    c->rebake_val++;
    if (c->rebake_val >= BMP_CNT) {
        c->rebake_val = -1;
        s_bmp_theme = c->rebake_theme;
        lv_timer_pause(t);
        FCLK_LOG(" 主题切换完成:%s", th->name);
    }
}
void flip_clock_set_theme(flip_clock_t *clock, int theme_idx)
{
    struct flip_clock *c = (struct flip_clock *)clock;
    if (!c || !c->root || !c->rebake_timer) {
        return;
    }
    theme_idx %= THEME_CNT;
    if (theme_idx < 0) {
        theme_idx += THEME_CNT;
    }
    if (c->rebake_val >= 0) {
        return;
    }
    if (theme_idx == s_theme_idx && s_bmp_theme == theme_idx) {
        return;
    }

    const flip_theme_t *th = theme_at(theme_idx);
    c->rebake_theme = theme_idx;
    c->rebake_val   = 0;

    s_theme_idx = theme_idx;

    s_bmp_theme = -1;

    {
        uint8_t v = (uint8_t)theme_idx;
        if (s_action_cb) s_action_cb(FLIP_ACTION_THEME, v);
    }

    apply_theme_widgets(c, th);
    lv_timer_resume(c->rebake_timer);
    FCLK_LOG(" 切换主题 → %s(每 %ums 重烘一位,约 %ums 扫完)",
             th->name, (unsigned)REBAKE_STEP_MS, (unsigned)(REBAKE_STEP_MS * BMP_CNT));
}
int flip_clock_get_theme(flip_clock_t *clock)
{
    (void)clock;
    return s_theme_idx;
}
static int cal_days_in_month(int y, int m)
{
    static const int t[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m < 1 || m > 12) {
        return 30;
    }
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) {
        return 29;
    }
    return t[m - 1];
}

static uint8_t s_cal_day[CAL_ROWS * 7];
static uint16_t s_cal_year;
static uint8_t s_cal_month;
static void cal_cell_click_cb(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= CAL_ROWS * 7 || !s_cal_day[idx]) return;
    /* 黄历接口本身带 date 参数，任意一天都能取到完整数据，
       不该像以前那样非今天就回一句「暂无该日期的黄历数据」 */
    ESP_LOGI("FLIP", "📅 点击 %u年%u月%u日 -> 取该日黄历",
             s_cal_year, s_cal_month, s_cal_day[idx]);
    almanac_open(s_cal_year, s_cal_month, s_cal_day[idx]);
}
static void cal_render_month(struct flip_clock *c, const struct clock_time *st)
{
    if (!c->cal_title || !st || !st->year) {
        return;
    }

    char buf[32];
    snprintf(buf, sizeof(buf), "%u 年 %u 月", st->year, st->month);
    lv_label_set_text(c->cal_title, buf);

    s_cal_year = (uint16_t)st->year;
    s_cal_month = (uint8_t)st->month;

    int first_wd = clock_weekday(st->year, st->month, 1);
    if (first_wd < 0 || first_wd > 6) {
        first_wd = 0;
    }
    int days = cal_days_in_month(st->year, st->month);

    for (int i = 0; i < CAL_ROWS * 7; i++) {
        lv_obj_t *cell = c->cal_cell[i];
        if (!cell) {
            continue;
        }
        int day = i - first_wd + 1;

        if (day < 1 || day > days) {
            lv_label_set_text(cell, "");
            lv_obj_set_style_bg_opa(cell, LV_OPA_TRANSP, 0);
            s_cal_day[i] = 0;
            lv_obj_clear_flag(cell, LV_OBJ_FLAG_CLICKABLE);
            continue;
        }

        char d[4];
        snprintf(d, sizeof(d), "%d", day);
        lv_label_set_text(cell, d);
        s_cal_day[i] = (uint8_t)day;
        lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);

        if (day == (int)st->day) {

            lv_obj_set_style_bg_color(cell, lv_color_hex(theme_at(s_theme_idx)->accent), 0);
            lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
            lv_obj_set_style_text_color(cell, lv_color_hex(CLK_BG_HEX), 0);
        } else {
            lv_obj_set_style_bg_opa(cell, LV_OPA_TRANSP, 0);

            int wd = i % 7;
            lv_obj_set_style_text_color(cell,
                                        lv_color_hex((wd == 0 || wd == 6)
                                                     ? theme_at(s_theme_idx)->accent
                                                     : theme_at(s_theme_idx)->text), 0);
        }
    }
}
static void build_calendar_panel(struct flip_clock *c, int32_t scr_w, int32_t scr_h)
{
    static const char *const wd_cn[7] = { "日", "一", "二", "三", "四", "五", "六" };
    const flip_theme_t *th = theme_at(s_theme_idx);

    c->cal_panel = lv_obj_create(c->root);
    plain_obj_init(c->cal_panel);
    lv_obj_set_size(c->cal_panel, CAL_PANEL_W - CAL_PANEL_MARGIN, scr_h - 2 * CAL_PANEL_MARGIN);
    lv_obj_align(c->cal_panel, LV_ALIGN_RIGHT_MID, -CAL_PANEL_MARGIN, 0);
    lv_obj_set_style_bg_opa(c->cal_panel, LV_OPA_TRANSP, 0);
    // 📅 点右侧日历打开黄历弹窗
    lv_obj_add_flag(c->cal_panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(c->cal_panel, cal_panel_click_cb, LV_EVENT_CLICKED, NULL);

    int32_t grid_w = CAL_CELL_W * 7;
    int32_t x0 = ((CAL_PANEL_W - CAL_PANEL_MARGIN) - grid_w) / 2;

    c->cal_title = lv_label_create(c->cal_panel);
    lv_obj_add_flag(c->cal_title, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(c->cal_title, "--");

    for (int i = 0; i < 7; i++) {
        lv_obj_t *h = lv_label_create(c->cal_panel);
        lv_obj_set_style_text_font(h, small_font(), 0);
        lv_obj_set_style_text_color(h, lv_color_hex(th->subtext), 0);
        lv_label_set_text(h, wd_cn[i]);
        lv_obj_set_size(h, CAL_CELL_W, CAL_WEEKHDR_H);
        lv_obj_set_style_text_align(h, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(h, LV_ALIGN_TOP_LEFT, x0 + i * CAL_CELL_W, CAL_GRID_TOP);
        c->cal_wd[i] = h;
    }

    for (int r = 0; r < CAL_ROWS; r++) {
        for (int i = 0; i < 7; i++) {
            lv_obj_t *cell = lv_label_create(c->cal_panel);
            lv_obj_set_style_text_font(cell, small_font(), 0);
            lv_obj_set_style_text_color(cell, lv_color_hex(th->text), 0);
            lv_label_set_text(cell, "");
            lv_obj_set_size(cell, CAL_CELL_W - 4, CAL_CELL_H - 4);
            lv_obj_set_style_text_align(cell, LV_TEXT_ALIGN_CENTER, 0);

            lv_obj_set_style_radius(cell, (CAL_CELL_H - 4) / 2, 0);
            lv_obj_set_style_bg_opa(cell, LV_OPA_TRANSP, 0);
            lv_obj_set_style_pad_top(cell, (CAL_CELL_H - 4 - 22) / 2, 0);
            lv_obj_align(cell, LV_ALIGN_TOP_LEFT,
                         x0 + i * CAL_CELL_W + 2,
                         CAL_GRID_TOP + CAL_WEEKHDR_H + r * CAL_CELL_H);

            lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(cell, cal_cell_click_cb, LV_EVENT_CLICKED,
                                (void *)(intptr_t)(r * 7 + i));
            c->cal_cell[r * 7 + i] = cell;
        }
    }
    (void)scr_w;
}
static void apply_time(struct flip_clock *c, const struct clock_time *st, int animate)
{
    int vals[DIGIT_COUNT] = {
        st->hour / 10, st->hour % 10,
        st->min  / 10, st->min  % 10,
    };

    for (int i = 0; i < DIGIT_COUNT; i++) {
        if (animate) {

            uint32_t delay = (uint32_t)(DIGIT_COUNT - 1 - i) * CASCADE_DELAY_MS;
            flip_digit_set_val(&c->digits[i], vals[i], delay);
        } else {
            flip_digit_set_val_no_anim(&c->digits[i], vals[i]);
        }
    }

    if (c->cal_valid || !st->year) {
        return;
    }
    if (c->date_lbl) {
        static const char *const week_cn[] = {
            "星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"
        };
        char buf[48];
        int wd = clock_weekday(st->year, st->month, st->day);
        if (wd < 0 || wd > 6) {
            wd = 0;
        }
        snprintf(buf, sizeof(buf), "%04u年%02u月%02u日  %s",
                 st->year, st->month, st->day, week_cn[wd]);
        lv_label_set_text(c->date_lbl, buf);
    }
}

static void clock_tick_cb(lv_timer_t *t) {
    struct flip_clock *c = lv_timer_get_user_data(t);
    if (!c || !c->visible) return;
    refresh_status_icons(c);
    refresh_reminder_icons(c);
    weather_info_t weather = {0};
    calendar_info_t calendar = {0};
    weather_service_copy_weather(&weather);
    weather_service_copy_calendar(&calendar);
    if (memcmp(&weather, &s_last_weather, sizeof(weather))) {
        s_last_weather = weather;
        flip_clock_set_weather(c, weather.city, weather.weather, weather.temperature, weather.wind);
    }
    if (memcmp(&calendar, &s_last_calendar, sizeof(calendar))) {
        s_last_calendar = calendar;
        flip_clock_set_calendar(c, calendar.date_str, calendar.weekday_str, calendar.lunar_str, calendar.chinese_year);
    }
    struct clock_time now;
    if (clock_read_rtc(&now)) return;
    int minute = (int)(now.hour * 60 + now.min);
    int date = (int)(now.year * 10000 + now.month * 100 + now.day);
    if (date != c->last_day) {
        c->last_day = date;
        c->cal_valid = 0;
        cal_render_month(c, &now);
        if (s_last_calendar.valid) flip_clock_set_calendar(c, calendar.date_str, calendar.weekday_str, calendar.lunar_str, calendar.chinese_year);
    }
    if (minute != c->last_min) {
        bool animate = c->last_min >= 0;
        c->last_min = minute;
        apply_time(c, &now, animate);
    }
}
void flip_clock_set_initial_theme(int index) { s_theme_idx = index >= 0 && index < THEME_CNT ? index : 0; }
flip_clock_t *flip_clock_create(lv_obj_t *parent)
{

    FCLK_LOG(" P4 小智首页：XL 时分钟与月历");

    struct flip_clock *c = (struct flip_clock *)calloc(1, sizeof(struct flip_clock));
    if (!c) {
        FCLK_LOG(" 结构体分配失败");
        return NULL;
    }

    c->rebake_val = -1;

    c->st_wifi_level = -2;
    c->st_batt_pct   = -2;
    c->st_batt_chg   = -2;
    c->st_theme      = -2;
    c->st_rem_cnt    = -2;

    int32_t scr_w = lv_obj_get_width(parent);
    int32_t scr_h = lv_obj_get_height(parent);
    if (scr_w <= 0) {
        scr_w = 1280;
    }
    if (scr_h <= 0) {
        scr_h = 452;
    }

    s_card_w = DIGIT_W;
    s_card_h = clamp_i32(scr_h - TOP_BAR_H - DATE_BAR_H - 16, DIGIT_H_MIN, DIGIT_H_MAX);

    const lv_font_t *font = &lv_font_segoeui_260;
    int32_t line_h = lv_font_get_line_height(font);

    s_text_y_offset = -((s_card_h - line_h) / 12);
    FCLK_LOG(" 卡片 %dx%d 字体行高 %d → 文字纵向偏移 %d",
             (int)s_card_w, (int)s_card_h, (int)line_h, (int)s_text_y_offset);

    c->root = lv_obj_create(parent);
    plain_obj_init(c->root);
    lv_obj_set_size(c->root, LV_PCT(100), LV_PCT(100));

    lv_obj_set_style_bg_color(c->root, CLK_BG, 0);
    lv_obj_set_style_bg_opa(c->root, LV_OPA_COVER, 0);

    if (build_digit_bitmaps(c->root, font, s_theme_idx) != 0) {
        FCLK_LOG(" 半页位图烘焙失败,放弃创建翻页时钟");
        lv_obj_delete(c->root);
        free(c);
        return NULL;
    }

    build_calendar_panel(c, scr_w, scr_h);
    build_top_bar(c, scr_w);
    build_status_icons(c);
    build_reminder_icon(c);
    c->st_rem_cnt = -1;
    build_ctrl_buttons(c);

    c->digit_row = lv_obj_create(c->root);
    plain_obj_init(c->digit_row);
    lv_obj_set_size(c->digit_row, LV_SIZE_CONTENT, s_card_h);
    lv_obj_set_style_bg_opa(c->digit_row, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(c->digit_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c->digit_row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(c->digit_row, PAIR_GAP, 0);
#if 0

    lv_obj_align(c->digit_row, LV_ALIGN_CENTER, 0, (TOP_BAR_H - DATE_BAR_H) / 2);
#else

    lv_obj_align(c->digit_row, LV_ALIGN_LEFT_MID,
                 (CLOCK_ZONE_W - (DIGIT_COUNT * s_card_w + COLON_W + DIGIT_COUNT * PAIR_GAP)) / 2,
                 (TOP_BAR_H - DATE_BAR_H) / 2);
#endif

    for (int i = 0; i < DIGIT_COUNT; i++) {
        flip_digit_init(&c->digits[i], c->digit_row, s_card_w, s_card_h, font);
        if (i == 1) {
            create_colon(c, c->digit_row);
        }
    }

    build_date_bar(c, scr_w);

    c->visible = 1;
    c->last_sec = -1;
    c->last_min = -1;
    c->last_day = -1;

    c->tick_timer = lv_timer_create(clock_tick_cb, 1000, c);

    c->rebake_timer = lv_timer_create(rebake_step_cb, REBAKE_STEP_MS, c);
    lv_timer_pause(c->rebake_timer);

    flip_clock_sync_now(c, 0);
    FCLK_LOG("首页已创建，卡片 %dx%d，主题「%s」，通过亮度菜单手动换色",
             (int)s_card_w, (int)s_card_h, theme_at(s_theme_idx)->name);
    return c;
}
void flip_clock_delete(flip_clock_t *clock)
{
    struct flip_clock *c = (struct flip_clock *)clock;
    if (!c) {
        return;
    }
    s_notice_bar = s_notice_title = s_notice_detail = NULL;
    s_notice_title_text[0] = s_notice_detail_text[0] = '\0';
    if (c->tick_timer) {
        lv_timer_delete(c->tick_timer);
        c->tick_timer = NULL;
    }
    if (c->colon_timer) {
        lv_timer_delete(c->colon_timer);
        c->colon_timer = NULL;
    }
    if (c->theme_timer) {
        lv_timer_delete(c->theme_timer);
        c->theme_timer = NULL;
    }
    if (c->rebake_timer) {
        lv_timer_delete(c->rebake_timer);
        c->rebake_timer = NULL;
    }

    popup_close();
    s_popup_owner = NULL;

    c->rebake_val = -1;
    for (int i = 0; i < DIGIT_COUNT; i++) {
        flip_digit_stop_anim(&c->digits[i]);
    }
    if (c->root) {
        lv_obj_delete(c->root);
        c->root = NULL;
    }
    free(c);
}
void flip_clock_set_visible(flip_clock_t *clock, int visible)
{
    struct flip_clock *c = (struct flip_clock *)clock;
    if (!c || !c->root) {
        return;
    }
    c->visible = visible ? 1 : 0;
    popup_close();
    if (visible) {
        lv_obj_clear_flag(c->root, LV_OBJ_FLAG_HIDDEN);
        lv_timer_resume(c->tick_timer);
        lv_timer_resume(c->colon_timer);
        flip_clock_sync_now(c, 0);
    } else {
        lv_obj_add_flag(c->root, LV_OBJ_FLAG_HIDDEN);
        lv_timer_pause(c->tick_timer);
        lv_timer_pause(c->colon_timer);
        for (int i = 0; i < DIGIT_COUNT; i++) {
            flip_digit_stop_anim(&c->digits[i]);
        }
    }
}

void flip_clock_sync_now(flip_clock_t *clock, int animate) {
    struct flip_clock *c = clock;
    if (!c) return;
    struct clock_time now = {0};
    if (clock_read_rtc(&now)) {
        lv_label_set_text(c->date_lbl, "等待联网校时");
        for (int i = 0; i < DIGIT_COUNT; ++i) flip_digit_set_val_no_anim(&c->digits[i], 0);
        c->last_min = -1;
    } else {
        c->last_min = now.hour * 60 + now.min;
        apply_time(c, &now, animate);
        cal_render_month(c, &now);
    }
    clock_tick_cb(c->tick_timer);
}
void flip_clock_set_weather(flip_clock_t *clock,
                            const char *city,
                            const char *weather,
                            const char *temperature,
                            const char *wind)
{
    struct flip_clock *c = (struct flip_clock *)clock;
    if (!c || !c->root) {
        return;
    }

    if (c->wx_city) {
        lv_label_set_text(c->wx_city, (city && city[0]) ? city : "--");
    }
    if (c->wx_text) {
        lv_label_set_text(c->wx_text, (weather && weather[0]) ? weather : "--");
    }
    if (c->wx_wind) {
        lv_label_set_text(c->wx_wind, wind ? wind : "");
    }
    if (c->wx_temp) {
        if (temperature && temperature[0]) {

            char num[16];
            size_t k = 0;
            const char *p = temperature;
            while (*p == ' ' || *p == '\t') {
                p++;
            }
            if (*p == '-' || *p == '+') {
                num[k++] = *p++;
            }
            while (k < sizeof(num) - 1 && ((*p >= '0' && *p <= '9') || *p == '.')) {
                num[k++] = *p++;
            }
            num[k] = '\0';

            char buf[24];

            snprintf(buf, sizeof(buf), "%s℃", k ? num : temperature);
            lv_label_set_text(c->wx_temp, buf);
        } else {
            lv_label_set_text(c->wx_temp, "--");
        }
    }
    if (c->wx_icon) {
        lv_image_set_src(c->wx_icon, map_weather_image(weather));
    }
}
void flip_clock_set_calendar(flip_clock_t *clock,
                             const char *date,
                             const char *weekday,
                             const char *lunar,
                             const char *chinese_year)
{
    struct flip_clock *c = (struct flip_clock *)clock;
    if (!c || !c->date_lbl) {
        return;
    }

    char buf[192];
    int n = 0;
    buf[0] = '\0';

    if (date && date[0]) {
        n += snprintf(buf + n, sizeof(buf) - n, "%s", date);
    }
    if (weekday && weekday[0] && n < (int)sizeof(buf)) {
        n += snprintf(buf + n, sizeof(buf) - n, "%s%s", n ? "  " : "", weekday);
    }
    if (lunar && lunar[0] && n < (int)sizeof(buf)) {
        n += snprintf(buf + n, sizeof(buf) - n, "%s农历%s", n ? "  ·  " : "", lunar);
    }

    (void)chinese_year;

    if (buf[0] == '\0') {
        return;
    }
    lv_label_set_text(c->date_lbl, buf);
    c->cal_valid = 1;
}
