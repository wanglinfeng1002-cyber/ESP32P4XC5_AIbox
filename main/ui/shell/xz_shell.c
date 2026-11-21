// -*- coding: utf-8 -*-
// 按 AC792N-XiaoZhi-XL 的三区聊天页移植，首页只通过听筒按钮或语音唤醒进入对话。
#include "xz_shell.h"
#include <stdlib.h>
#include <string.h>
#include "app_assets.h"
#include "studio_style.h"
#include "esp_log.h"
#include "flip_clock.h"
#include "lvgl.h"

#define XZ_STATUS_H 56
#define XZ_MAX_MESSAGES 40
#define XZ_MAX_BUBBLE_BYTES 4096

static lv_obj_t *s_status_bar, *s_status_label, *s_clock_label;
static lv_obj_t *s_home_button;
static lv_obj_t *s_emo_panel, *s_emo_image, *s_chat_panel, *s_home_layer;
static lv_obj_t *s_bot_row, *s_bot_label;
static flip_clock_t *s_clock;
static bool s_home;
static xz_shell_state_t s_state;
static xz_shell_wake_cb_t s_wake_cb;
static xz_shell_wake_cb_t s_home_cb;
static xz_shell_wake_cb_t s_auto_chat_active_cb;
static xz_shell_wake_cb_t s_auto_chat_idle_cb;
static bool s_chat_active;

#define XZ_EMOJI_VIEW_PX 256
static xz_emotion_resolver_t s_emotion_resolver;
static void *s_emotion_context;

static void paint_bubble(lv_obj_t *bubble, const flip_theme_colors_t *tc) {
    xz_shell_role_t role = (xz_shell_role_t)(intptr_t)lv_obj_get_user_data(bubble);
    lv_obj_t *label = lv_obj_get_child(bubble, 0);
    lv_obj_set_style_bg_color(bubble, lv_color_hex(role == XZ_ROLE_USER ? tc->accent : tc->surface), 0);
    lv_obj_set_style_bg_opa(bubble, role == XZ_ROLE_SYSTEM ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(role == XZ_ROLE_USER ? tc->bg :
                                                   role == XZ_ROLE_SYSTEM ? tc->subtext : tc->text), 0);
}

static void apply_theme(void) {
    flip_theme_colors_t tc;
    flip_clock_get_theme_colors(&tc);
    lv_obj_set_style_bg_color(lv_screen_active(), lv_color_hex(tc.bg), 0);
    lv_obj_set_style_text_color(s_status_label, lv_color_hex(tc.accent), 0);
    lv_obj_set_style_text_color(s_clock_label, lv_color_hex(tc.subtext), 0);
    lv_obj_set_style_bg_color(s_home_button, lv_color_hex(STUDIO_WALNUT), 0);
    lv_obj_set_style_text_color(s_home_button, lv_color_hex(STUDIO_PAPER), 0);
    for (uint32_t i = 0; i < lv_obj_get_child_count(s_chat_panel); ++i) {
        paint_bubble(lv_obj_get_child(lv_obj_get_child(s_chat_panel, i), 0), &tc);
    }
}

void xz_shell_set_wake_cb(xz_shell_wake_cb_t cb) { s_wake_cb = cb; }
void xz_shell_set_home_cb(xz_shell_wake_cb_t cb) { s_home_cb = cb; }
void xz_shell_set_auto_page_cb(xz_shell_wake_cb_t on_chat_active,
                               xz_shell_wake_cb_t on_chat_idle) {
    s_auto_chat_active_cb = on_chat_active;
    s_auto_chat_idle_cb = on_chat_idle;
}
void xz_shell_set_clock_visible(bool visible) {
    if (!s_home_layer || !s_clock) return;
    if (visible) {
        lv_obj_remove_flag(s_home_layer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_home_layer);
        flip_clock_set_visible(s_clock, true);
        s_home = true;
    } else {
        flip_clock_set_visible(s_clock, false);
        lv_obj_add_flag(s_home_layer, LV_OBJ_FLAG_HIDDEN);
        s_home = false;
    }
}
void xz_shell_set_chat_active(bool active) {
    s_chat_active = active;
    if (active) {
        xz_shell_set_clock_visible(false);
    }
}
static void home_cb(lv_event_t *e) { (void)e; if (s_home_cb) s_home_cb(); }

static void touch_cb(lv_event_t *e) {
    (void)e;
    // 回答时点击打断，聆听和连接期间忽略点击，避免重复建链或关闭录音。
    if (s_chat_active && (s_state == XZ_SHELL_IDLE || s_state == XZ_SHELL_ERROR ||
                          s_state == XZ_SHELL_SPEAKING) && s_wake_cb) s_wake_cb();
}

static void bind_touch(lv_obj_t *obj) {
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    // 使用短点击，拖动聊天记录或长按不会误触发打断。
    lv_obj_add_event_cb(obj, touch_cb, LV_EVENT_SHORT_CLICKED, NULL);
}

esp_err_t xz_shell_create(void) {
    lv_obj_t *scr = lv_screen_active();
    if (!scr) return ESP_ERR_INVALID_STATE;
    int w = lv_display_get_horizontal_resolution(lv_display_get_default());
    int h = lv_display_get_vertical_resolution(lv_display_get_default());
    int emo_w = w * 36 / 100;
    lv_obj_set_style_text_font(scr, app_assets_font_ui_25(), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    studio_add_backdrop(scr);
    s_status_bar = lv_obj_create(scr);

    lv_obj_remove_style_all(s_status_bar);
    lv_obj_set_size(s_status_bar, w, XZ_STATUS_H);
    /* ⚠️ lv_obj_remove_style_all 不会清 LV_OBJ_FLAG_SCROLLABLE，
       不显式关掉这块条也能被手指拖动。除了聊天记录，其余区域一律不滚。 */
    lv_obj_remove_flag(s_status_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(s_status_bar, LV_OPA_COVER, 0);
    studio_add_ivory_panel(s_status_bar);
    bind_touch(s_status_bar);
    s_status_label = lv_label_create(s_status_bar);
    lv_label_set_text(s_status_label, "等待联网");
    lv_obj_set_width(s_status_label, w - 300);
    lv_label_set_long_mode(s_status_label, LV_LABEL_LONG_DOT);
    lv_obj_align(s_status_label, LV_ALIGN_LEFT_MID, 20, 0);
    s_clock_label = lv_label_create(s_status_bar);
    lv_label_set_text(s_clock_label, "--:--");
    lv_obj_align(s_clock_label, LV_ALIGN_RIGHT_MID, -120, 0);
    lv_obj_t *home = lv_button_create(s_status_bar);
    studio_add_wood_key(home, STUDIO_KEY_WALNUT);
    s_home_button = home;
    lv_obj_set_style_shadow_width(home, 0, 0);
    lv_obj_set_size(home, 82, 40);
    lv_obj_align(home, LV_ALIGN_RIGHT_MID, -16, 0);
    lv_obj_add_event_cb(home, home_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *home_label = lv_label_create(home);
    lv_label_set_text(home_label, "首页"); lv_obj_center(home_label);
    s_emo_panel = lv_obj_create(scr);
    lv_obj_remove_style_all(s_emo_panel);
    lv_obj_set_size(s_emo_panel, emo_w, h - XZ_STATUS_H);
    lv_obj_remove_flag(s_emo_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(s_emo_panel, 0, XZ_STATUS_H);
    lv_obj_set_style_bg_opa(s_emo_panel, LV_OPA_TRANSP, 0);
    bind_touch(s_emo_panel);
    s_emo_image = lv_image_create(s_emo_panel);
    lv_image_set_antialias(s_emo_image, true);
    xz_shell_set_emotion("neutral");
    lv_obj_center(s_emo_image);
    s_chat_panel = lv_obj_create(scr);
    lv_obj_remove_style_all(s_chat_panel);
    lv_obj_set_size(s_chat_panel, w - emo_w - 30, h - XZ_STATUS_H - 32);
    lv_obj_set_style_bg_color(s_chat_panel, lv_color_hex(STUDIO_PAPER), 0);
    lv_obj_set_style_bg_opa(s_chat_panel, LV_OPA_COVER, 0);
    studio_add_ivory_panel(s_chat_panel);
    lv_obj_set_style_radius(s_chat_panel, 16, 0);
    lv_obj_set_pos(s_chat_panel, emo_w + 8, XZ_STATUS_H + 14);
    lv_obj_set_style_pad_all(s_chat_panel, 16, 0);
    lv_obj_set_style_pad_row(s_chat_panel, 10, 0);
    lv_obj_set_flex_flow(s_chat_panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_chat_panel, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_chat_panel, LV_SCROLLBAR_MODE_AUTO);
    bind_touch(s_chat_panel);
    s_home_layer = lv_obj_create(scr);
    lv_obj_remove_style_all(s_home_layer);
    lv_obj_set_size(s_home_layer, w, h);
    lv_obj_set_style_bg_color(s_home_layer, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_home_layer, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_home_layer, LV_OBJ_FLAG_SCROLLABLE);
    // 首页背景吞掉点击，只有具体按钮处理操作。
    lv_obj_add_flag(s_home_layer, LV_OBJ_FLAG_CLICKABLE);
    flip_clock_set_theme_changed_cb(apply_theme);
    s_clock = flip_clock_create(s_home_layer);
    if (!s_clock) return ESP_ERR_NO_MEM;
    apply_theme();
    s_home = true;
    s_state = XZ_SHELL_IDLE;
    ESP_LOGI("xz_shell", "主界面已创建：全屏翻页时钟、三区对话、暖木机器人表情");
    return ESP_OK;
}

xz_shell_state_t xz_shell_state_from_status(const char *text) {
    if (!text || !*text) return XZ_SHELL_IDLE;
    // 先识别失败与待机，避免“聆听失败”或“回答结束”被当成活动对话。
    if (strstr(text, "失败") || strstr(text, "断开") || strstr(text, "缺少")) return XZ_SHELL_ERROR;
    if (strstr(text, "待机") || strstr(text, "返回主页")) return XZ_SHELL_IDLE;
    if (strstr(text, "准备语音唤醒")) return XZ_SHELL_CONNECTING;
    if (strstr(text, "聆听") && !strstr(text, "停止聆听")) return XZ_SHELL_LISTENING;
    if (strstr(text, "正在回答") || strstr(text, "等待小智回答")) return XZ_SHELL_SPEAKING;
    return XZ_SHELL_CONNECTING;
}

void xz_shell_set_status(xz_shell_state_t state, const char *text) {
    s_state = state;
    if (text && *text) lv_label_set_text(s_status_label, text);
    if (state == XZ_SHELL_LISTENING || state == XZ_SHELL_SPEAKING) {
        if (s_auto_chat_active_cb) {
            s_auto_chat_active_cb();
        } else {
            xz_shell_exit_standby();
        }
    } else if (state == XZ_SHELL_IDLE) {
        xz_shell_end_bot_turn();
        xz_shell_set_emotion("neutral");
        if (s_auto_chat_idle_cb) {
            s_auto_chat_idle_cb();
        } else {
            xz_shell_enter_standby();
        }
    }
}

void xz_shell_set_emotion_resolver(xz_emotion_resolver_t resolver, void *context) {
    s_emotion_resolver = resolver;
    s_emotion_context = context;
}

void xz_shell_set_emotion(const char *emotion) {
    const char *name = emotion && *emotion ? emotion : "neutral";
    const lv_image_dsc_t *dsc = s_emotion_resolver ? s_emotion_resolver(name, s_emotion_context) : NULL;
    xz_shell_set_emotion_image(dsc ? dsc : studio_robot_portrait());
}

void xz_shell_set_emotion_image(const lv_image_dsc_t *dsc) {
    if (!s_emo_image || !dsc) return;
    lv_image_set_src(s_emo_image, dsc);
    // PNG 的原始描述符宽度为零，控件在解析图源后才有实际尺寸。
    int32_t width = lv_image_get_src_width(s_emo_image);
    if (width > 0) lv_image_set_scale(s_emo_image, LV_SCALE_NONE * XZ_EMOJI_VIEW_PX / width);
}

void xz_shell_end_bot_turn(void) { s_bot_row = s_bot_label = NULL; }

void xz_shell_add_message(xz_shell_role_t role, const char *text) {
    if (!text || !*text || !s_chat_panel) return;
    if (role == XZ_ROLE_USER) xz_shell_end_bot_turn();
    if (role != XZ_ROLE_SYSTEM) {
        if (s_auto_chat_active_cb) {
            s_auto_chat_active_cb();
        } else {
            xz_shell_exit_standby();
        }
    }
    if (role == XZ_ROLE_ASSISTANT && s_bot_label) {
        const char *old = lv_label_get_text(s_bot_label);
        size_t old_len = strlen(old), add_len = strlen(text);
        if (old_len + add_len <= XZ_MAX_BUBBLE_BYTES) {
            char *joined = malloc(old_len + add_len + 1);
            if (!joined) { ESP_LOGW("xz_shell", "聊天气泡合并失败：内存不足"); return; }
            memcpy(joined, old, old_len);
            memcpy(joined + old_len, text, add_len + 1);
            lv_label_set_text(s_bot_label, joined);
            free(joined);
            lv_obj_update_layout(s_chat_panel);
            lv_obj_scroll_to_view(s_bot_row, LV_ANIM_ON);
            return;
        }
        xz_shell_end_bot_turn();
    }
    while (lv_obj_get_child_count(s_chat_panel) >= XZ_MAX_MESSAGES) {
        lv_obj_t *old = lv_obj_get_child(s_chat_panel, 0);
        if (old == s_bot_row) xz_shell_end_bot_turn();
        lv_obj_delete(old);
    }
    lv_obj_t *row = lv_obj_create(s_chat_panel);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *bubble = lv_obj_create(row);
    lv_obj_remove_style_all(bubble);
    lv_obj_set_size(bubble, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(bubble, 14, 0);
    lv_obj_set_style_pad_hor(bubble, 16, 0);
    lv_obj_set_style_pad_ver(bubble, 10, 0);
    lv_obj_remove_flag(bubble, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(bubble, (void *)(intptr_t)role);
    lv_obj_t *label = lv_label_create(bubble);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_max_width(label, (lv_obj_get_width(s_chat_panel) - 32) * 7 / 10, 0);
    lv_label_set_text(label, text);
    lv_obj_align(bubble, role == XZ_ROLE_USER ? LV_ALIGN_RIGHT_MID :
                         role == XZ_ROLE_SYSTEM ? LV_ALIGN_CENTER : LV_ALIGN_LEFT_MID, 0, 0);
    flip_theme_colors_t tc;
    flip_clock_get_theme_colors(&tc);
    paint_bubble(bubble, &tc);
    if (role != XZ_ROLE_SYSTEM) studio_add_wood_key(bubble, role == XZ_ROLE_USER ? STUDIO_KEY_WALNUT : STUDIO_KEY_MAPLE);
    if (role == XZ_ROLE_ASSISTANT) { s_bot_row = row; s_bot_label = label; }
    lv_obj_update_layout(s_chat_panel);
    lv_obj_scroll_to_view(row, LV_ANIM_ON);
}

void xz_shell_clear_messages(void) {
    if (!s_chat_panel) return;
    xz_shell_end_bot_turn();
    lv_obj_clean(s_chat_panel);
}

void xz_shell_set_clock(const char *hhmm) {
    if (s_clock_label && hhmm && strcmp(lv_label_get_text(s_clock_label), hhmm))
        lv_label_set_text(s_clock_label, hhmm);
}
void xz_shell_enter_standby(void) {
    if (s_home || !s_clock) return;
    lv_obj_remove_flag(s_home_layer, LV_OBJ_FLAG_HIDDEN);
    flip_clock_set_visible(s_clock, true);
    s_home = true;
}
void xz_shell_exit_standby(void) {
    if (!s_home || !s_clock) return;
    flip_clock_set_visible(s_clock, false);
    lv_obj_add_flag(s_home_layer, LV_OBJ_FLAG_HIDDEN);
    s_home = false;
}
bool xz_shell_in_standby(void) { return s_home; }
