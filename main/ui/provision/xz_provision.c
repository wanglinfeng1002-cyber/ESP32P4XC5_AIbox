// -*- coding: utf-8 -*-
// 配网作为首页叠加层，所有网络操作由应用工作任务执行。
#include "xz_provision.h"
#include <string.h>
#include "app_assets.h"
#include "studio_style.h"
#include "flip_clock.h"
#include "lvgl.h"

static lv_obj_t *s_panel, *s_status, *s_list, *s_ssid, *s_password, *s_keyboard;
static xz_provision_request_cb_t s_request;
static xz_provision_close_cb_t s_close_cb;
static wifi_scanner_scan_result_t s_scan;
static int s_selected = -1;
static flip_theme_colors_t s_colors;

static void style_button(lv_obj_t *button, studio_key_t material) {
    studio_add_wood_key(button, material);
    lv_obj_set_style_bg_color(button, lv_color_hex(s_colors.accent), 0);
    lv_obj_set_style_text_color(button, lv_color_hex(s_colors.bg), 0);
    lv_obj_set_style_radius(button, 12, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(STUDIO_WALNUT), LV_STATE_PRESSED);
    lv_obj_set_style_shadow_width(button, 0, 0);
}

void xz_provision_set_request_cb(xz_provision_request_cb_t cb) { s_request = cb; }
void xz_provision_set_close_cb(xz_provision_close_cb_t cb) { s_close_cb = cb; }
void xz_provision_close(void) {
    if (s_panel) lv_obj_delete(s_panel);
    s_panel = s_status = s_list = s_ssid = s_password = s_keyboard = NULL;
    s_selected = -1;
}
static void close_cb(lv_event_t *e) {
    (void)e;
    xz_provision_close();
    if (s_close_cb) s_close_cb();
}
static void scan_cb(lv_event_t *e) {
    (void)e;
    lv_label_set_text(s_status, "正在扫描附近网络…");
    if (s_request) s_request(NULL, NULL);
}
static void select_cb(lv_event_t *e) {
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    if (index < 0 || index >= (int)s_scan.count) return;
    s_selected = index;
    lv_label_set_text(s_ssid, s_scan.aps[index].ssid);
    lv_textarea_set_text(s_password, "");
    lv_label_set_text(s_status, s_scan.aps[index].auth_mode ? "输入密码后连接" : "开放网络，可直接连接");
}
static void connect_cb(lv_event_t *e) {
    (void)e;
    if (s_selected < 0) { lv_label_set_text(s_status, "请先选择左侧网络"); return; }
    const char *password = lv_textarea_get_text(s_password);
    if (s_scan.aps[s_selected].auth_mode && strlen(password) < 8) {
        lv_label_set_text(s_status, "Wi-Fi 密码至少需要 8 位"); return;
    }
    lv_label_set_text(s_status, "正在连接…");
    if (s_request) s_request(s_scan.aps[s_selected].ssid, password);
}
static lv_obj_t *button(lv_obj_t *parent, const char *text, int x, int y, int w, lv_event_cb_t cb) {
    lv_obj_t *btn = lv_button_create(parent);
    style_button(btn, cb == connect_cb ? STUDIO_KEY_SAGE : STUDIO_KEY_WALNUT);
    lv_obj_set_pos(btn, x, y); lv_obj_set_size(btn, w, 44);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *label = lv_label_create(btn);
    lv_label_set_text(label, text); lv_obj_center(label);
    return btn;
}
void xz_provision_open(void) {
    if (s_panel) { lv_obj_move_foreground(s_panel); return; }
    flip_theme_colors_t tc;
    flip_clock_get_theme_colors(&tc);
    s_colors = tc;
    s_panel = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_panel);
    lv_obj_set_size(s_panel, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_panel, lv_color_hex(tc.bg), 0);
    lv_obj_set_style_bg_opa(s_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(s_panel, lv_color_hex(tc.text), 0);
    lv_obj_set_style_text_font(s_panel, app_assets_font_ui_25(), 0);
    lv_obj_add_flag(s_panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_SCROLLABLE);
    studio_add_ivory_panel(s_panel);
    s_status = lv_label_create(s_panel);
    lv_obj_set_pos(s_status, 24, 20);
    lv_obj_set_width(s_status, 800);
    lv_label_set_text(s_status, "正在扫描附近网络…");
    button(s_panel, "重新扫描", 950, 8, 160, scan_cb);
    button(s_panel, "返回", 1140, 8, 110, close_cb);
    s_list = lv_obj_create(s_panel);
    lv_obj_set_pos(s_list, 16, 64); lv_obj_set_size(s_list, 380, 372);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    /* 网络可能超过一屏，这一块是页面上唯一需要滚的，且只允许竖向 */
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_AUTO);
    // 外层 s_panel 已有象牙纸面，滚动列表使用纯色底 + 细边框以减少滚动重采样开销。
    lv_obj_set_style_bg_color(s_list, lv_color_hex(tc.surface), 0);
    lv_obj_set_style_bg_opa(s_list, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_list, lv_color_hex(tc.surface2), 0);
    s_ssid = lv_label_create(s_panel);
    lv_obj_set_pos(s_ssid, 420, 66);
    lv_label_set_text(s_ssid, "选择网络");
    s_password = lv_textarea_create(s_panel);
    lv_obj_set_pos(s_password, 420, 105); lv_obj_set_size(s_password, 640, 52);
    lv_textarea_set_one_line(s_password, true);
    lv_textarea_set_password_mode(s_password, true);
    lv_textarea_set_max_length(s_password, 63);
    lv_textarea_set_placeholder_text(s_password, "Wi-Fi 密码");
    lv_obj_set_style_bg_color(s_password, lv_color_hex(tc.surface), 0);
    lv_obj_set_style_text_color(s_password, lv_color_hex(tc.text), 0);
    lv_obj_set_style_border_color(s_password, lv_color_hex(tc.subtext), 0);
    button(s_panel, "连接", 1090, 109, 160, connect_cb);
    s_keyboard = lv_keyboard_create(s_panel);
    // 键盘占满右侧剩余高度（1280x452 的屏，从 y=176 到底部留 8px 边）
    lv_obj_set_size(s_keyboard, 840, 268);
    lv_obj_align(s_keyboard, LV_ALIGN_TOP_LEFT, 420, 176);
    lv_keyboard_set_textarea(s_keyboard, s_password);
    lv_obj_set_style_radius(s_keyboard, 11, 0);
    lv_obj_set_style_radius(s_keyboard, 7, LV_PART_ITEMS);
    lv_obj_set_style_border_color(s_keyboard, lv_color_hex(STUDIO_RIM), LV_PART_ITEMS);
    lv_obj_set_style_border_width(s_keyboard, 1, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(s_keyboard, lv_color_hex(STUDIO_RIM), LV_PART_ITEMS | LV_STATE_PRESSED);
    // LV_FONT_DEFAULT 是 Montserrat 14，在这块 6.2 寸屏上的键帽里小得看不清；
    // 换 Montserrat 24（LVGL 内置字体自带 LV_SYMBOL_* 图标，退格/换行键不会变方块）。
    lv_obj_set_style_text_font(s_keyboard, app_assets_font_number_24(), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(s_keyboard, lv_color_hex(tc.bg), 0);
    lv_obj_set_style_bg_opa(s_keyboard, LV_OPA_50, 0);
    lv_obj_set_style_bg_color(s_keyboard, lv_color_hex(tc.surface), LV_PART_ITEMS);
    lv_obj_set_style_text_color(s_keyboard, lv_color_hex(tc.text), LV_PART_ITEMS);
    if (s_request) s_request(NULL, NULL);
}
void xz_provision_update(wifi_scanner_event_t event, const wifi_scanner_scan_result_t *scan) {
    if (!s_panel) return;
    switch (event) {
    case WIFI_SCANNER_EVT_SCAN_DONE:
        if (!scan) return;
        s_scan = *scan; s_selected = -1;
        lv_obj_clean(s_list);
        lv_label_set_text(s_ssid, "选择网络");
        lv_label_set_text(s_status, scan->count ? "选择网络并输入密码" : "没有找到网络，请重新扫描");
        for (size_t i = 0; i < s_scan.count; ++i) {
            lv_obj_t *btn = lv_button_create(s_list);
            style_button(btn, STUDIO_KEY_MAPLE);
            lv_obj_set_style_bg_color(btn, lv_color_hex(STUDIO_LINEN), 0);
            lv_obj_set_style_text_color(btn, lv_color_hex(STUDIO_INK), 0);
            lv_obj_set_style_text_color(btn, lv_color_hex(STUDIO_INK), LV_STATE_PRESSED);
            lv_obj_set_size(btn, LV_PCT(100), 52);
            lv_obj_add_event_cb(btn, select_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
            lv_obj_t *label = lv_label_create(btn);
            lv_obj_set_width(label, 310); lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
            lv_label_set_text(label, s_scan.aps[i].ssid); lv_obj_center(label);
        }
        break;
    case WIFI_SCANNER_EVT_CONNECTED: lv_label_set_text(s_status, "连接成功，已保存网络；可返回首页"); break;
    case WIFI_SCANNER_EVT_CONNECTING: lv_label_set_text(s_status, "正在连接…"); break;
    case WIFI_SCANNER_EVT_CONNECT_FAILED: lv_label_set_text(s_status, "连接失败，请检查密码或重新选择网络"); break;
    case WIFI_SCANNER_EVT_SCAN_FAILED: lv_label_set_text(s_status, "扫描失败，请稍后重试"); break;
    case WIFI_SCANNER_EVT_SCAN_STARTED: lv_label_set_text(s_status, "正在扫描附近网络…"); break;
    case WIFI_SCANNER_EVT_DISCONNECTED: lv_label_set_text(s_status, "网络已断开"); break;
    }
}
