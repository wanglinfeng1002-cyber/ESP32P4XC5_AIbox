// -*- coding: utf-8 -*-
// 🖥️ 小智主屏外壳实现，布局说明见 xz_shell.h。

#include "xz_shell.h"

#include <string.h>

#include "app_assets.h"
#include "app_page_runtime.h"
#include "esp_log.h"
#include "lv_flip_clock.h"
#include "lvgl.h"

static const char *TAG = "xz_shell";

// ── 布局常量（逻辑分辨率 1280x452 横屏）──
#define SHELL_W        1280
#define SHELL_H        452
#define STATUS_H       44
#define CONTENT_H      (SHELL_H - STATUS_H)
#define EMO_PANEL_W    408
#define CHAT_PANEL_W   (SHELL_W - EMO_PANEL_W)
#define CHAT_PAD       16
#define BUBBLE_MAX_W   (CHAT_PANEL_W - CHAT_PAD * 4)
#define CHAT_MAX_MSGS  30   // 超出后从顶部丢弃，避免长会话把 PSRAM 吃光

// ── 配色（深色底，和表情/气泡对比）──
#define COL_BG        lv_color_hex(0x101418)
#define COL_STATUS_BG lv_color_hex(0x1A2027)
#define COL_TEXT      lv_color_hex(0xE8ECF1)
#define COL_TEXT_DIM  lv_color_hex(0x8A94A0)
#define COL_BUBBLE_AI lv_color_hex(0x232B34)
#define COL_BUBBLE_ME lv_color_hex(0x2E7D5B)

static lv_obj_t *s_screen;
static lv_obj_t *s_status_bar;
static lv_obj_t *s_status_label;
static lv_obj_t *s_wifi_icon;
static lv_obj_t *s_clock_label;
static lv_obj_t *s_emo_panel;
static lv_obj_t *s_emo_label;
static lv_obj_t *s_chat_panel;
static lv_obj_t *s_standby_layer;

static bool s_standby;
static char s_emotion[16] = "neutral";

// 表情用颜文字，和杰理版一致：不依赖 GIF/图片素材，换表情零素材成本
static const struct {
  const char *name;
  const char *face;
} k_emotions[] = {
    {"neutral",   "( ˘ ³˘ )"},
    {"happy",     "( ^‿^ )"},
    {"laughing",  "( ≧▽≦ )"},
    {"sad",       "( ╥﹏╥ )"},
    {"angry",     "( >_< )"},
    {"surprised", "( o_O )"},
    {"thinking",  "( ・_・? )"},
    {"sleepy",    "( -_- ) zZ"},
    {"loving",    "( ♥‿♥ )"},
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

// ── 触摸：待机时任意处点击退出待机 ──
static void shell_touch_cb(lv_event_t *e) {
  LV_UNUSED(e);
  if (s_standby) {
    xz_shell_exit_standby();
  }
}

static void build_status_bar(void) {
  s_status_bar = lv_obj_create(s_screen);
  lv_obj_remove_style_all(s_status_bar);
  lv_obj_set_size(s_status_bar, SHELL_W, STATUS_H);
  lv_obj_set_pos(s_status_bar, 0, 0);
  lv_obj_set_style_bg_color(s_status_bar, COL_STATUS_BG, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(s_status_bar, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_remove_flag(s_status_bar, LV_OBJ_FLAG_SCROLLABLE);

  s_status_label = lv_label_create(s_status_bar);
  lv_obj_set_style_text_font(s_status_label, app_assets_font_ui_25(), LV_PART_MAIN);
  lv_obj_set_style_text_color(s_status_label, COL_TEXT, LV_PART_MAIN);
  lv_label_set_text(s_status_label, state_text(XZ_SHELL_IDLE));
  lv_obj_align(s_status_label, LV_ALIGN_LEFT_MID, 16, 0);

  s_clock_label = lv_label_create(s_status_bar);
  lv_obj_set_style_text_font(s_clock_label, app_assets_font_ui_25(), LV_PART_MAIN);
  lv_obj_set_style_text_color(s_clock_label, COL_TEXT, LV_PART_MAIN);
  lv_label_set_text(s_clock_label, "--:--");
  lv_obj_align(s_clock_label, LV_ALIGN_RIGHT_MID, -16, 0);

  s_wifi_icon = lv_image_create(s_status_bar);
  lv_image_set_src(s_wifi_icon, app_assets_get_image(APP_IMAGE_WIFI_1));
  lv_obj_align_to(s_wifi_icon, s_clock_label, LV_ALIGN_OUT_LEFT_MID, -12, 0);
}

static void build_emotion_panel(void) {
  s_emo_panel = lv_obj_create(s_screen);
  lv_obj_remove_style_all(s_emo_panel);
  lv_obj_set_size(s_emo_panel, EMO_PANEL_W, CONTENT_H);
  lv_obj_set_pos(s_emo_panel, 0, STATUS_H);
  lv_obj_remove_flag(s_emo_panel, LV_OBJ_FLAG_SCROLLABLE);

  s_emo_label = lv_label_create(s_emo_panel);
  lv_obj_set_style_text_font(s_emo_label, app_assets_font_title_40(), LV_PART_MAIN);
  lv_obj_set_style_text_color(s_emo_label, COL_TEXT, LV_PART_MAIN);
  lv_label_set_text(s_emo_label, emotion_face(s_emotion));
  lv_obj_center(s_emo_label);
}

static void build_chat_panel(void) {
  s_chat_panel = lv_obj_create(s_screen);
  lv_obj_remove_style_all(s_chat_panel);
  lv_obj_set_size(s_chat_panel, CHAT_PANEL_W, CONTENT_H);
  lv_obj_set_pos(s_chat_panel, EMO_PANEL_W, STATUS_H);
  lv_obj_set_style_pad_all(s_chat_panel, CHAT_PAD, LV_PART_MAIN);
  lv_obj_set_flex_flow(s_chat_panel, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(s_chat_panel, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_START,
                        LV_FLEX_ALIGN_START);
  lv_obj_set_scroll_dir(s_chat_panel, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(s_chat_panel, LV_SCROLLBAR_MODE_AUTO);
}

esp_err_t xz_shell_create(void) {
  s_screen = lv_screen_active();
  if (!s_screen) {
    ESP_LOGE(TAG, "❌ 没有活动屏幕");
    return ESP_FAIL;
  }

  lv_obj_remove_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(s_screen, COL_BG, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(s_screen, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_add_flag(s_screen, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(s_screen, shell_touch_cb, LV_EVENT_CLICKED, NULL);

  build_status_bar();
  build_emotion_panel();
  build_chat_panel();

  ESP_LOGI(TAG, "✅ 主屏已就绪（状态栏 %d + 表情 %d / 聊天 %d）", STATUS_H,
           EMO_PANEL_W, CHAT_PANEL_W);
  return ESP_OK;
}

void xz_shell_set_state(xz_shell_state_t state) {
  if (s_status_label) {
    lv_label_set_text(s_status_label, state_text(state));
  }
}

void xz_shell_set_emotion(const char *emotion) {
  if (!emotion || !*emotion) {
    return;
  }
  if (strcmp(s_emotion, emotion) == 0) {
    return;  // 没变就不写，避免无谓失效重绘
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

  // 超出上限先丢最老的一条，长会话不会无限吃内存
  while (lv_obj_get_child_count(s_chat_panel) >= CHAT_MAX_MSGS) {
    lv_obj_delete(lv_obj_get_child(s_chat_panel, 0));
  }

  lv_obj_t *bubble = lv_obj_create(s_chat_panel);
  lv_obj_remove_style_all(bubble);
  lv_obj_set_width(bubble, LV_SIZE_CONTENT);
  lv_obj_set_style_max_width(bubble, BUBBLE_MAX_W, LV_PART_MAIN);
  lv_obj_set_height(bubble, LV_SIZE_CONTENT);
  lv_obj_set_style_pad_all(bubble, 10, LV_PART_MAIN);
  lv_obj_set_style_margin_bottom(bubble, 8, LV_PART_MAIN);
  lv_obj_set_style_radius(bubble, 12, LV_PART_MAIN);
  lv_obj_set_style_bg_color(bubble, from_user ? COL_BUBBLE_ME : COL_BUBBLE_AI,
                            LV_PART_MAIN);
  lv_obj_set_style_bg_opa(bubble, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_remove_flag(bubble, LV_OBJ_FLAG_SCROLLABLE);
  // 用户消息靠右，AI 靠左
  lv_obj_set_style_align(bubble, from_user ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID,
                         LV_PART_MAIN);

  lv_obj_t *label = lv_label_create(bubble);
  lv_obj_set_style_text_font(label, app_assets_font_ui_25(), LV_PART_MAIN);
  lv_obj_set_style_text_color(label, COL_TEXT, LV_PART_MAIN);
  lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(label, LV_SIZE_CONTENT);
  lv_obj_set_style_max_width(label, BUBBLE_MAX_W - 20, LV_PART_MAIN);
  lv_label_set_text(label, text);

  lv_obj_scroll_to_view(bubble, LV_ANIM_ON);
}

void xz_shell_set_clock(const char *hhmm) {
  if (s_clock_label && hhmm && *hhmm) {
    lv_label_set_text(s_clock_label, hhmm);
  }
}

void xz_shell_set_wifi_bars(int bars) {
  if (!s_wifi_icon) {
    return;
  }
  if (bars <= 0) {
    lv_obj_add_flag(s_wifi_icon, LV_OBJ_FLAG_HIDDEN);
    return;
  }
  if (bars > 4) {
    bars = 4;
  }
  lv_obj_remove_flag(s_wifi_icon, LV_OBJ_FLAG_HIDDEN);
  lv_image_set_src(s_wifi_icon,
                   app_assets_get_image((app_image_id_t)(APP_IMAGE_WIFI_1 + bars - 1)));
}

// ── 待机层 ──
static void standby_back_cb(void *user_ctx) {
  LV_UNUSED(user_ctx);
  xz_shell_exit_standby();
}

void xz_shell_enter_standby(void) {
  if (s_standby) {
    return;
  }
  if (!s_standby_layer) {
    s_standby_layer = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_standby_layer);
    lv_obj_set_size(s_standby_layer, SHELL_W, SHELL_H);
    lv_obj_set_pos(s_standby_layer, 0, 0);
    lv_obj_set_style_bg_color(s_standby_layer, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_standby_layer, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_remove_flag(s_standby_layer, LV_OBJ_FLAG_SCROLLABLE);
    ui_flip_clock_create(s_standby_layer);
    ui_flip_clock_set_back_cb(standby_back_cb, NULL);
  }
  lv_obj_remove_flag(s_standby_layer, LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(s_standby_layer);
  ui_flip_clock_show();
  s_standby = true;
  ESP_LOGI(TAG, "🕰️ 进入待机翻页时钟");
}

void xz_shell_exit_standby(void) {
  if (!s_standby) {
    return;
  }
  ui_flip_clock_hide();
  if (s_standby_layer) {
    lv_obj_add_flag(s_standby_layer, LV_OBJ_FLAG_HIDDEN);
  }
  s_standby = false;
  ESP_LOGI(TAG, "🖥️ 退出待机，回到主屏");
}

bool xz_shell_in_standby(void) { return s_standby; }
