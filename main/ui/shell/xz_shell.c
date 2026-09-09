// -*- coding: utf-8 -*-
// 🖥️ 小智主屏外壳实现。
//
// 布局、配色、尺寸全部照抄杰理 AC7923AF_XiaoZhi_AXS15260D_6_2in 的
// app_lvgl_page.c（xiaozhi_ui_create / xz_ui_apply_theme / xz_chat_add），
// 不是按文字描述另行设计的。逐项对照见 xz_shell.h。

#include "xz_shell.h"

#include <string.h>

#include "app_assets.h"
#include "app_page_runtime.h"
#include "esp_log.h"
#include "lv_flip_clock.h"
#include "lvgl.h"

static const char *TAG = "xz_shell";

// ── 与杰理版逐字对齐的常量 ──
#define XZ_UI_STATUS_BAR_H    56   // 杰理 app_lvgl_page.c:54
#define XZ_UI_CHAT_MAX_MSG    40   // 杰理 app_lvgl_page.c:55，超出删最旧
#define XZ_UI_STANDBY_CLOCK_S 20   // 杰理 app_lvgl_page.c:60，无操作回待机

// 气泡角色，写进 user_data，切主题时据此重新着色（杰理 xz_chat_add 的约定）
#define XZ_ROLE_USER   1
#define XZ_ROLE_BOT    2
#define XZ_ROLE_SYSTEM 3

static lv_obj_t *s_status_bar;
static lv_obj_t *s_status_label;
static lv_obj_t *s_clock_label;
static lv_obj_t *s_emo_panel;
static lv_obj_t *s_emo_label;   // 表情（本工程用文字表情，见 xz_shell.h 的偏差说明）
static lv_obj_t *s_big_clock;   // 待机大时钟，与表情互斥
static lv_obj_t *s_chat_panel;
static lv_obj_t *s_flip_layer;

static bool s_standby;
static uint32_t s_last_active_ms;
static char s_emotion[16] = "neutral";
static lv_timer_t *s_standby_timer;
static xz_shell_wake_cb_t s_wake_cb;

// 表情：杰理版用 Twemoji 64px 图片放大 4 倍（256px）。本工程没有那套图片素材，
// 暂用文字表情占位，尺寸和居中方式保持一致，换成图片时只改这一处。
static const struct {
  const char *name;
  const char *face;
} k_emotions[] = {
    {"neutral", "( ˘ ³˘ )"},   {"happy", "( ^‿^ )"},
    {"laughing", "( ≧▽≦ )"},   {"sad", "( ╥﹏╥ )"},
    {"angry", "( >_< )"},      {"surprised", "( o_O )"},
    {"thinking", "( ・_・? )"}, {"sleepy", "( -_- ) zZ"},
    {"loving", "( ♥‿♥ )"},
};

static const char *emotion_face(const char *name) {
  if (name && *name) {
    for (size_t i = 0; i < sizeof(k_emotions) / sizeof(k_emotions[0]); i++) {
      if (strcmp(k_emotions[i].name, name) == 0) {
        return k_emotions[i].face;
      }
    }
  }
  return k_emotions[0].face;
}

static const char *state_text(xz_shell_state_t st) {
  switch (st) {
    case XZ_SHELL_LISTENING:  return "聆听中";
    case XZ_SHELL_SPEAKING:   return "回答中";
    case XZ_SHELL_CONNECTING: return "连接中";
    case XZ_SHELL_IDLE:
    default:                  return "待机中";
  }
}

// ── 🎨 配色统一由时钟主题驱动（杰理 xz_ui_apply_theme）──
static void apply_theme(void) {
  flip_theme_colors_t tc;
  ui_flip_clock_get_theme_colors(&tc);

  lv_obj_t *scr = lv_screen_active();
  if (scr) {
    lv_obj_set_style_bg_color(scr, tc.bg, 0);
  }
  if (s_status_bar) {
    lv_obj_set_style_bg_color(s_status_bar, tc.surface2, 0);
  }
  if (s_status_label) {
    lv_obj_set_style_text_color(s_status_label, tc.accent, 0);
  }
  if (s_clock_label) {
    lv_obj_set_style_text_color(s_clock_label, tc.subtext, 0);
  }
  // 🖤 左侧表情区跟屏幕底色，不用 surface2：暖色主题下大面积上色会和右侧割裂
  if (s_emo_panel) {
    lv_obj_set_style_bg_color(s_emo_panel, tc.bg, 0);
  }
  if (s_emo_label) {
    lv_obj_set_style_text_color(s_emo_label, tc.accent, 0);
  }
  if (s_big_clock) {
    lv_obj_set_style_text_color(s_big_clock, tc.accent, 0);
  }

  // 💬 屏上已有的历史气泡一起换色，否则切主题后新旧两套配色
  if (!s_chat_panel) {
    return;
  }
  const uint32_t rows = lv_obj_get_child_count(s_chat_panel);
  for (uint32_t i = 0; i < rows; i++) {
    lv_obj_t *row = lv_obj_get_child(s_chat_panel, i);
    if (!row || lv_obj_get_child_count(row) == 0) {
      continue;
    }
    lv_obj_t *label = lv_obj_get_child(row, 0);
    const int role = (int)(intptr_t)lv_obj_get_user_data(row);
    switch (role) {
      case XZ_ROLE_USER:
        lv_obj_set_style_bg_color(row, tc.accent, 0);
        lv_obj_set_style_text_color(label, tc.bg, 0);
        break;
      case XZ_ROLE_BOT:
        lv_obj_set_style_bg_color(row, tc.surface2, 0);
        lv_obj_set_style_text_color(label, tc.subtext, 0);
        break;
      default:
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(label, tc.subtext, 0);
        break;
    }
  }
}

void xz_shell_set_wake_cb(xz_shell_wake_cb_t cb) { s_wake_cb = cb; }

// ── 触摸：任何交互都刷新待机计时；待机时点击退出待机并唤醒对话 ──
//    LVGL 的滑动手势不产生 CLICKED，所以"点击=唤醒 / 拖动=翻聊天记录"互不冲突
static void touch_cb(lv_event_t *e) {
  s_last_active_ms = lv_tick_get();
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
    return;  // PRESSED 只用来续待机计时
  }
  if (s_standby) {
    xz_shell_exit_standby();
  }
  if (s_wake_cb) {
    s_wake_cb();
  }
}

static void attach_touch(lv_obj_t *obj) {
  lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(obj, touch_cb, LV_EVENT_PRESSED, NULL);
  lv_obj_add_event_cb(obj, touch_cb, LV_EVENT_CLICKED, NULL);
}

// 无操作满 XZ_UI_STANDBY_CLOCK_S 秒回待机时钟
static void standby_timer_cb(lv_timer_t *t) {
  LV_UNUSED(t);
  if (s_standby) {
    return;
  }
  if (lv_tick_elaps(s_last_active_ms) >= XZ_UI_STANDBY_CLOCK_S * 1000u) {
    xz_shell_enter_standby();
  }
}

esp_err_t xz_shell_create(void) {
  lv_obj_t *scr = lv_screen_active();
  if (!scr) {
    ESP_LOGE(TAG, "❌ 没有活动屏幕");
    return ESP_FAIL;
  }

  int scr_w = lv_obj_get_width(scr);
  int scr_h = lv_obj_get_height(scr);
  if (scr_w <= 0) scr_w = 1280;
  if (scr_h <= 0) scr_h = 452;
  const int body_h = scr_h - XZ_UI_STATUS_BAR_H;
  const int emo_w = scr_w * 36 / 100;  // 杰理原式，1280 → 460

  lv_obj_set_style_text_font(scr, app_assets_font_ui_25(), 0);
  lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  // ── 顶部状态栏 ──
  s_status_bar = lv_obj_create(scr);
  lv_obj_remove_style_all(s_status_bar);
  lv_obj_set_size(s_status_bar, scr_w, XZ_UI_STATUS_BAR_H);
  lv_obj_align(s_status_bar, LV_ALIGN_TOP_LEFT, 0, 0);
  lv_obj_set_style_bg_opa(s_status_bar, LV_OPA_COVER, 0);
  lv_obj_remove_flag(s_status_bar, LV_OBJ_FLAG_SCROLLABLE);
  attach_touch(s_status_bar);

  s_status_label = lv_label_create(s_status_bar);
  lv_label_set_text(s_status_label, "启动中…");
  lv_obj_set_style_text_font(s_status_label, app_assets_font_ui_25(), 0);
  lv_obj_align(s_status_label, LV_ALIGN_LEFT_MID, 20, 0);

  s_clock_label = lv_label_create(s_status_bar);
  lv_label_set_text(s_clock_label, "");
  lv_obj_set_style_text_font(s_clock_label, app_assets_font_ui_25(), 0);
  lv_obj_align(s_clock_label, LV_ALIGN_RIGHT_MID, -20, 0);

  // ── 左侧表情面板 ──
  s_emo_panel = lv_obj_create(scr);
  lv_obj_remove_style_all(s_emo_panel);
  lv_obj_set_size(s_emo_panel, emo_w, body_h);
  lv_obj_align(s_emo_panel, LV_ALIGN_TOP_LEFT, 0, XZ_UI_STATUS_BAR_H);
  lv_obj_set_style_bg_opa(s_emo_panel, LV_OPA_COVER, 0);
  lv_obj_remove_flag(s_emo_panel, LV_OBJ_FLAG_SCROLLABLE);
  attach_touch(s_emo_panel);

  s_emo_label = lv_label_create(s_emo_panel);
  lv_obj_set_style_text_font(s_emo_label, app_assets_font_title_40(), 0);
  lv_label_set_text(s_emo_label, emotion_face(s_emotion));
  lv_obj_center(s_emo_label);

  // 🕐 待机大时钟，与表情互斥，默认隐藏
  s_big_clock = lv_label_create(s_emo_panel);
  lv_obj_set_style_text_font(s_big_clock, app_assets_font_clock_320(), 0);
  lv_label_set_text(s_big_clock, "");
  lv_obj_center(s_big_clock);
  lv_obj_add_flag(s_big_clock, LV_OBJ_FLAG_HIDDEN);

  // ── 右侧聊天面板（透明底，可滚动）──
  s_chat_panel = lv_obj_create(scr);
  lv_obj_remove_style_all(s_chat_panel);
  lv_obj_set_size(s_chat_panel, scr_w - emo_w, body_h);
  lv_obj_align(s_chat_panel, LV_ALIGN_TOP_LEFT, emo_w, XZ_UI_STATUS_BAR_H);
  lv_obj_set_style_bg_opa(s_chat_panel, LV_OPA_TRANSP, 0);
  lv_obj_set_style_pad_all(s_chat_panel, 16, 0);
  lv_obj_set_style_pad_row(s_chat_panel, 10, 0);
  lv_obj_set_flex_flow(s_chat_panel, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_scroll_dir(s_chat_panel, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(s_chat_panel, LV_SCROLLBAR_MODE_AUTO);
  // 🖱️ 聊天区占屏 64%，也要能"点一下唤醒"：LVGL 滑动手势不产生 CLICKED，
  //    所以 点击=触发对话 / 拖动=翻聊天记录 互不冲突
  attach_touch(s_chat_panel);

  // ── 🕰️ 待机全屏翻页时钟层（空壳常驻，实例按需创建）──
  s_flip_layer = lv_obj_create(scr);
  lv_obj_remove_style_all(s_flip_layer);
  lv_obj_set_size(s_flip_layer, scr_w, scr_h);
  lv_obj_align(s_flip_layer, LV_ALIGN_TOP_LEFT, 0, 0);
  lv_obj_set_style_bg_color(s_flip_layer, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(s_flip_layer, LV_OPA_COVER, 0);
  lv_obj_set_style_pad_all(s_flip_layer, 0, 0);
  lv_obj_remove_flag(s_flip_layer, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(s_flip_layer, LV_OBJ_FLAG_HIDDEN);
  // 时钟层全屏盖住三区布局，CLICKABLE 吞掉点击避免透到底下的聊天区
  attach_touch(s_flip_layer);
  ui_flip_clock_create(s_flip_layer);

  // 🎨 注册完立刻套用一次，免得首帧还是硬编码配色
  ui_flip_clock_set_theme_changed_cb(apply_theme);
  apply_theme();

  s_last_active_ms = lv_tick_get();
  s_standby_timer = app_page_runtime_timer_create(APP_PAGE_MAIN, standby_timer_cb,
                                                  1000, NULL);

  // 🕰️ 开机即以"待机"姿态起步：杰理定版的首页就是翻页时钟，不是聊天三分栏
  xz_shell_enter_standby();

  ESP_LOGI(TAG, "✅ 主屏已就绪（状态栏 %d｜表情 %d｜聊天 %d，开机进待机时钟）",
           XZ_UI_STATUS_BAR_H, emo_w, scr_w - emo_w);
  return ESP_OK;
}

void xz_shell_set_state(xz_shell_state_t state) {
  if (s_status_label) {
    lv_label_set_text(s_status_label, state_text(state));
  }
  if (state != XZ_SHELL_IDLE) {
    s_last_active_ms = lv_tick_get();
  }
}

void xz_shell_set_emotion(const char *emotion) {
  if (!emotion || !*emotion || strcmp(s_emotion, emotion) == 0) {
    return;
  }
  strncpy(s_emotion, emotion, sizeof(s_emotion) - 1);
  s_emotion[sizeof(s_emotion) - 1] = '\0';
  if (s_emo_label) {
    lv_label_set_text(s_emo_label, emotion_face(s_emotion));
  }
}

void xz_shell_add_message(bool from_user, const char *text) {
  if (!s_chat_panel || !text || !*text) {
    return;
  }

  while (lv_obj_get_child_count(s_chat_panel) >= XZ_UI_CHAT_MAX_MSG) {
    lv_obj_delete(lv_obj_get_child(s_chat_panel, 0));
  }

  flip_theme_colors_t tc;
  ui_flip_clock_get_theme_colors(&tc);
  const int role = from_user ? XZ_ROLE_USER : XZ_ROLE_BOT;

  lv_obj_t *row = lv_obj_create(s_chat_panel);
  lv_obj_remove_style_all(row);
  lv_obj_set_width(row, LV_SIZE_CONTENT);
  lv_obj_set_height(row, LV_SIZE_CONTENT);
  lv_obj_set_style_max_width(row, lv_obj_get_width(s_chat_panel) - 64, 0);
  lv_obj_set_style_pad_all(row, 10, 0);
  lv_obj_set_style_radius(row, 12, 0);
  lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(row, from_user ? tc.accent : tc.surface2, 0);
  lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_align(row, from_user ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID, 0);
  lv_obj_set_user_data(row, (void *)(intptr_t)role);

  lv_obj_t *label = lv_label_create(row);
  lv_obj_set_style_text_font(label, app_assets_font_ui_25(), 0);
  lv_obj_set_style_text_color(label, from_user ? tc.bg : tc.subtext, 0);
  lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_max_width(label, lv_obj_get_width(s_chat_panel) - 84, 0);
  lv_label_set_text(label, text);

  lv_obj_update_layout(s_chat_panel);
  lv_obj_scroll_to_view(row, LV_ANIM_ON);
}

void xz_shell_set_clock(const char *hhmm) {
  if (s_clock_label && hhmm && *hhmm) {
    lv_label_set_text(s_clock_label, hhmm);
  }
}

// ── 待机层 ──
void xz_shell_enter_standby(void) {
  if (s_standby || !s_flip_layer) {
    return;
  }
  lv_obj_remove_flag(s_flip_layer, LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(s_flip_layer);
  ui_flip_clock_show();
  s_standby = true;
  ESP_LOGI(TAG, "🕰️ 进入待机翻页时钟");
}

void xz_shell_exit_standby(void) {
  if (!s_standby) {
    return;
  }
  ui_flip_clock_hide();
  if (s_flip_layer) {
    lv_obj_add_flag(s_flip_layer, LV_OBJ_FLAG_HIDDEN);
  }
  s_standby = false;
  s_last_active_ms = lv_tick_get();
  ESP_LOGI(TAG, "🖥️ 退出待机，回到主屏");
}

bool xz_shell_in_standby(void) { return s_standby; }
