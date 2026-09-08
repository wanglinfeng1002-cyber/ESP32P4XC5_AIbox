// -*- coding: utf-8 -*-
#include "ai_chat_page.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_assets.h"
#include "app_nav_button.h"
#include "app_page_runtime.h"
#include "app_task_manager.h"
#include "esp_log.h"
#include "xiaozhi_chat_component.h"

static const char *TAG = "ai_chat";

static lv_obj_t *s_root = NULL;
static lv_obj_t *s_status_label = NULL;
static lv_obj_t *s_chat_list = NULL;
static lv_obj_t *s_empty_label = NULL;
static lv_obj_t *s_orb = NULL;
static lv_obj_t *s_orb_core = NULL;
static lv_obj_t *s_touch_area = NULL;
static void (*s_back_cb)(void *user_ctx) = NULL;
static void *s_back_user_ctx = NULL;
static bool s_ui_talking = false;
static bool s_hold_talking = false;
static bool s_exit_requested = false;
static uint32_t s_touch_guard_until_ms = 0;

enum {
  AI_CHAT_HEADER_H = 48,
  AI_CHAT_BODY_PAD_X = 30,
  AI_CHAT_BODY_GAP = 24,
  AI_CHAT_ORB_PANEL_W = 260,
  AI_CHAT_CHAT_PANEL_W = 900,
  AI_CHAT_PANEL_H = 360,
  AI_CHAT_BUBBLE_MAX_W = 600,
  AI_CHAT_HISTORY_MAX = 24,
};

typedef struct {
  char role[24];
  char text[320];
} ai_chat_async_message_t;

typedef enum {
  AI_CHAT_VISUAL_CONNECTING = 0,
  AI_CHAT_VISUAL_READY,
  AI_CHAT_VISUAL_LISTENING,
  AI_CHAT_VISUAL_SPEAKING,
  AI_CHAT_VISUAL_ERROR,
} ai_chat_visual_state_t;

static ai_chat_visual_state_t s_visual_state = AI_CHAT_VISUAL_CONNECTING;

typedef struct {
  char role[16];
  char text[300];
} ai_chat_history_item_t;

static ai_chat_history_item_t s_history[AI_CHAT_HISTORY_MAX];
static int s_history_count = 0;

static void request_back(const char *reason);
static void request_back_now(const char *reason);

static lv_obj_t *create_label(lv_obj_t *parent, const char *text,
                              const lv_font_t *font, lv_color_t color) {
  lv_obj_t *label = lv_label_create(parent);
  lv_label_set_text(label, text);
  lv_obj_set_style_text_font(label, font, 0);
  lv_obj_set_style_text_color(label, color, 0);
  lv_obj_set_style_text_letter_space(label, 0, 0);
  return label;
}

static void style_surface(lv_obj_t *obj, lv_color_t bg, lv_color_t border) {
  lv_obj_set_style_radius(obj, 8, 0);
  lv_obj_set_style_bg_color(obj, bg, 0);
  lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(obj, 1, 0);
  lv_obj_set_style_border_color(obj, border, 0);
  lv_obj_set_style_shadow_width(obj, 0, 0);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

static void set_visual_state(ai_chat_visual_state_t state) {
  if (!s_orb || !s_orb_core) {
    return;
  }

  s_visual_state = state;
  if (state != AI_CHAT_VISUAL_LISTENING) {
    s_ui_talking = false;
    s_hold_talking = false;
  }

  lv_color_t ring = lv_color_hex(0x3B82F6);
  lv_color_t core = lv_color_hex(0x60A5FA);

  switch (state) {
    case AI_CHAT_VISUAL_READY:
      ring = lv_color_hex(0x22C55E);
      core = lv_color_hex(0x86EFAC);
      break;
    case AI_CHAT_VISUAL_LISTENING:
      ring = lv_color_hex(0x38BDF8);
      core = lv_color_hex(0x7DD3FC);
      break;
    case AI_CHAT_VISUAL_SPEAKING:
      ring = lv_color_hex(0xF59E0B);
      core = lv_color_hex(0xFCD34D);
      break;
    case AI_CHAT_VISUAL_ERROR:
      ring = lv_color_hex(0xEF4444);
      core = lv_color_hex(0xFCA5A5);
      break;
    case AI_CHAT_VISUAL_CONNECTING:
    default:
      ring = lv_color_hex(0x64748B);
      core = lv_color_hex(0xCBD5E1);
      break;
  }

  lv_obj_set_style_border_color(s_orb, ring, 0);
  lv_obj_set_style_bg_color(s_orb_core, core, 0);
}

static void update_visual_from_status(const char *text) {
  if (!text) {
    return;
  }
  if (strstr(text, "失败") || strstr(text, "错误") || strstr(text, "断开")) {
    set_visual_state(AI_CHAT_VISUAL_ERROR);
  } else if (strstr(text, "正在回答") || strstr(text, "回答中") ||
             strstr(text, "等待小智回答") || strstr(text, "等待回答")) {
    set_visual_state(AI_CHAT_VISUAL_SPEAKING);
  } else if (strstr(text, "聆听") || strstr(text, "说话")) {
    set_visual_state(AI_CHAT_VISUAL_LISTENING);
  } else if (strstr(text, "就绪") || strstr(text, "已连接") ||
             strstr(text, "待机") || strstr(text, "打断")) {
    set_visual_state(AI_CHAT_VISUAL_READY);
  } else {
    set_visual_state(AI_CHAT_VISUAL_CONNECTING);
  }
}

static void set_status_text(const char *text) {
  if (!text) {
    return;
  }
  if (s_status_label) {
    lv_label_set_text(s_status_label, text);
  }
  update_visual_from_status(text);
}

static bool role_is_user(const char *role) {
  return role && strcmp(role, "我") == 0;
}

static bool role_is_assistant(const char *role) {
  return role && strcmp(role, "小智") == 0;
}

static bool role_should_show_in_chat(const char *role) {
  return role_is_user(role) || role_is_assistant(role) ||
         (role && (strcmp(role, "错误") == 0 || strcmp(role, "激活") == 0));
}

static void refresh_empty_label(void) {
  if (!s_empty_label) {
    return;
  }
  if (s_history_count == 0) {
    lv_obj_remove_flag(s_empty_label, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_add_flag(s_empty_label, LV_OBJ_FLAG_HIDDEN);
  }
}

static void add_message_bubble(const char *role, const char *text) {
  if (!s_chat_list || !role || !text || text[0] == '\0') {
    return;
  }

  const bool is_user = role_is_user(role);
  const bool is_assistant = role_is_assistant(role);

  lv_obj_t *row = lv_obj_create(s_chat_list);
  lv_obj_remove_style_all(row);
  lv_obj_set_width(row, LV_PCT(100));
  lv_obj_set_height(row, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, is_user ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

  lv_obj_t *bubble = lv_obj_create(row);
  lv_obj_remove_style_all(bubble);
  lv_obj_set_width(bubble, LV_SIZE_CONTENT);
  lv_obj_set_height(bubble, LV_SIZE_CONTENT);
  lv_obj_set_style_max_width(bubble, AI_CHAT_BUBBLE_MAX_W, 0);
  lv_obj_set_style_radius(bubble, 8, 0);
  lv_obj_set_style_pad_left(bubble, 16, 0);
  lv_obj_set_style_pad_right(bubble, 16, 0);
  lv_obj_set_style_pad_top(bubble, 10, 0);
  lv_obj_set_style_pad_bottom(bubble, 10, 0);
  lv_obj_set_style_bg_opa(bubble, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(bubble, 1, 0);
  lv_obj_set_style_shadow_width(bubble, 0, 0);

  lv_color_t bg = lv_color_hex(0x172033);
  lv_color_t border = lv_color_hex(0x2B3B52);
  lv_color_t text_color = lv_color_hex(0xF8FAFC);
  if (is_user) {
    bg = lv_color_hex(0x0F766E);
    border = lv_color_hex(0x2DD4BF);
  } else if (is_assistant) {
    bg = lv_color_hex(0x1E293B);
    border = lv_color_hex(0x334155);
  } else {
    bg = lv_color_hex(0x3B1D1D);
    border = lv_color_hex(0xEF4444);
  }
  lv_obj_set_style_bg_color(bubble, bg, 0);
  lv_obj_set_style_border_color(bubble, border, 0);

  lv_obj_t *label = create_label(bubble, text, app_assets_font_ui_25(),
                                 text_color);
  lv_obj_set_width(label, LV_SIZE_CONTENT);
  lv_obj_set_style_max_width(label, AI_CHAT_BUBBLE_MAX_W - 32, 0);
  lv_obj_set_style_text_line_space(label, 4, 0);
  lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);

  refresh_empty_label();
  lv_obj_scroll_to_view(row, LV_ANIM_OFF);
}

static void render_history(void) {
  if (!s_chat_list) {
    return;
  }
  lv_obj_clean(s_chat_list);
  for (int i = 0; i < s_history_count; ++i) {
    add_message_bubble(s_history[i].role, s_history[i].text);
  }
  refresh_empty_label();
}

static void append_history_message(const char *role, const char *text) {
  if (!role_should_show_in_chat(role) || !text || text[0] == '\0') {
    return;
  }
  if (s_history_count > 0) {
    ai_chat_history_item_t *last = &s_history[s_history_count - 1];
    if (strcmp(last->role, role) == 0 && strcmp(last->text, text) == 0) {
      return;
    }
  }
  if (s_history_count >= AI_CHAT_HISTORY_MAX) {
    memmove(&s_history[0], &s_history[1],
            sizeof(s_history[0]) * (AI_CHAT_HISTORY_MAX - 1));
    s_history_count = AI_CHAT_HISTORY_MAX - 1;
    if (s_chat_list) {
      render_history();
    }
  }
  ai_chat_history_item_t *item = &s_history[s_history_count++];
  size_t role_len = strlen(role);
  if (role_len >= sizeof(item->role)) role_len = sizeof(item->role) - 1;
  memcpy(item->role, role, role_len);
  item->role[role_len] = '\0';
  size_t text_len = strlen(text);
  if (text_len >= sizeof(item->text)) text_len = sizeof(item->text) - 1;
  memcpy(item->text, text, text_len);
  item->text[text_len] = '\0';
  add_message_bubble(item->role, item->text);
}

static void apply_status_async(void *arg) {
  char *status_text = (char *)arg;
  if (!status_text) {
    return;
  }
  // 🛡️ 页面已退出（s_root == NULL）时丢弃，避免误写已销毁控件
  if (s_root) {
    set_status_text(status_text);
  }
  free(status_text);
}

static void apply_message_async(void *arg) {
  ai_chat_async_message_t *message = (ai_chat_async_message_t *)arg;
  if (!message) {
    return;
  }
  // 🛡️ 页面已退出后到达的异步消息直接丢弃，避免再次写入 s_history[]
  // 造成下次进入页面看到"幽灵消息"
  if (s_root) {
    append_history_message(message->role, message->text);
  }
  free(message);
}

void ai_chat_page_append_message(const char *role, const char *text) {
  if (!role || !text) {
    return;
  }
  // 🛡️ 页面未挂载时静默丢弃，避免历史数组被组件回调污染
  if (!s_root) {
    return;
  }

  ai_chat_async_message_t *message =
      (ai_chat_async_message_t *)calloc(1, sizeof(ai_chat_async_message_t));
  if (!message) {
    ESP_LOGW(TAG, "⚠️ AI聊天异步消息缓存申请失败");
    return;
  }
  snprintf(message->role, sizeof(message->role), "%s", role);
  snprintf(message->text, sizeof(message->text), "%s", text);
  if (app_page_runtime_lvgl_async_call(apply_message_async, message) !=
      ESP_OK) {
    free(message);
  }
}

static void component_status_cb(const char *text, void *user_ctx) {
  LV_UNUSED(user_ctx);
  ai_chat_page_show_status(text);
}

static void component_message_cb(const char *role, const char *text,
                                 void *user_ctx) {
  LV_UNUSED(user_ctx);
  ai_chat_page_append_message(role, text);
}

static void component_exit_async_cb(void *arg) {
  LV_UNUSED(arg);
  if (!s_root || app_task_manager_current_page() != APP_PAGE_AI_CHAT) {
    ESP_LOGW(TAG, "⚠️ 小智退下回调到达时页面已离开，忽略切页");
    s_exit_requested = false;
    return;
  }
  request_back_now("小智已退下");
}

static void component_exit_cb(void *user_ctx) {
  LV_UNUSED(user_ctx);
  if (!s_root || s_exit_requested) {
    return;
  }
  s_exit_requested = true;
  ESP_LOGI(TAG, "🏠 收到小智退下请求，投递主页切换");
  esp_err_t ret = app_page_runtime_lvgl_async_call(component_exit_async_cb, NULL);
  if (ret != ESP_OK) {
    s_exit_requested = false;
    ESP_LOGW(TAG, "⚠️ 小智退下切页投递失败: %s, 尝试直接切页", esp_err_to_name(ret));
    request_back_now("小智退下(同步回退)");
  }
}

static void request_back_now(const char *reason) {
  ESP_LOGI(TAG, "🏠 AI聊天页面请求返回主页: %s", reason ? reason : "未知");
  if (s_back_cb) {
    s_back_cb(s_back_user_ctx);
  }
}

static void request_back(const char *reason) {
  if (s_exit_requested) {
    ESP_LOGI(TAG, "⏳ AI聊天页面返回主页请求已在处理");
    return;
  }
  s_exit_requested = true;
  request_back_now(reason);
}

static void back_clicked_cb(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
    return;
  }
  request_back("HOME按钮");
}

static void begin_talk_from_ui(bool auto_listen) {
  if (s_ui_talking) {
    return;
  }

  ESP_LOGI(TAG, "🎤 AI聊天主页%s开始说话", auto_listen ? "点按唤醒" : "长按");
  s_ui_talking = true;
  set_visual_state(AI_CHAT_VISUAL_LISTENING);

  esp_err_t ret = auto_listen ? xiaozhi_chat_component_start_auto_listening()
                              : xiaozhi_chat_component_start_listening();
  if (ret != ESP_OK) {
    char err_text[96];
    snprintf(err_text, sizeof(err_text), "开始聆听失败: %s",
             esp_err_to_name(ret));
    s_ui_talking = false;
    s_hold_talking = false;
    set_status_text(err_text);
    ESP_LOGW(TAG, "⚠️ %s", err_text);
    return;
  }
}

static void end_talk_from_ui(void) {
  if (!s_ui_talking) {
    return;
  }

  ESP_LOGI(TAG, "🎤 AI聊天主页结束说话");
  s_ui_talking = false;
  xiaozhi_chat_component_stop_listening();
  set_visual_state(AI_CHAT_VISUAL_SPEAKING);
}

static void abort_speaking_from_ui(void) {
  ESP_LOGI(TAG, "🛑 AI聊天主页点按打断回答");
  esp_err_t ret = xiaozhi_chat_component_abort_speaking();
  if (ret == ESP_OK) {
    s_ui_talking = false;
    s_hold_talking = false;
    set_status_text("已打断回答，语音唤醒待机");
  } else {
    char err_text[96];
    snprintf(err_text, sizeof(err_text), "打断回答失败: %s",
             esp_err_to_name(ret));
    set_status_text(err_text);
    ESP_LOGW(TAG, "⚠️ %s", err_text);
  }
}

static void handle_circle_action_from_ui(void) {
  if (s_visual_state == AI_CHAT_VISUAL_SPEAKING) {
    abort_speaking_from_ui();
  } else if (s_ui_talking || s_visual_state == AI_CHAT_VISUAL_LISTENING) {
    end_talk_from_ui();
  } else {
    begin_talk_from_ui(true);
  }
}

static bool touch_input_guard_active(void);

static void talk_event_cb(lv_event_t *e) {
  lv_event_code_t code = lv_event_get_code(e);
  if (touch_input_guard_active()) {
    lv_event_stop_bubbling(e);
    return;
  }

  if (code == LV_EVENT_SHORT_CLICKED) {
    ESP_LOGI(TAG, "👆 AI聊天触摸事件: short_clicked");
    handle_circle_action_from_ui();
    lv_event_stop_bubbling(e);
  } else if (code == LV_EVENT_LONG_PRESSED) {
    ESP_LOGI(TAG, "👆 AI聊天触摸事件: long_pressed");
    s_hold_talking = true;
    begin_talk_from_ui(false);
    lv_event_stop_bubbling(e);
  } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
    ESP_LOGI(TAG, "👆 AI聊天触摸事件: release code=%d", (int)code);
    if (s_hold_talking) {
      s_hold_talking = false;
      end_talk_from_ui();
    }
    lv_event_stop_bubbling(e);
  }
}

static void page_gesture_cb(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_GESTURE) {
    return;
  }

  lv_indev_t *indev = lv_indev_active();
  if (!indev) {
    return;
  }

  lv_dir_t dir = lv_indev_get_gesture_dir(indev);
  if (dir == LV_DIR_TOP || dir == LV_DIR_BOTTOM) {
    request_back(dir == LV_DIR_TOP ? "上滑" : "下滑");
    lv_indev_wait_release(indev);
    lv_event_stop_bubbling(e);
  }
}

static void attach_talk_events(lv_obj_t *obj) {
  lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(obj, talk_event_cb, LV_EVENT_SHORT_CLICKED, NULL);
  lv_obj_add_event_cb(obj, talk_event_cb, LV_EVENT_LONG_PRESSED, NULL);
  lv_obj_add_event_cb(obj, talk_event_cb, LV_EVENT_RELEASED, NULL);
  lv_obj_add_event_cb(obj, talk_event_cb, LV_EVENT_PRESS_LOST, NULL);
}

static bool touch_input_guard_active(void) {
  if (s_touch_guard_until_ms == 0) {
    return false;
  }
  return (int32_t)(lv_tick_get() - s_touch_guard_until_ms) < 0;
}

static void build_header(lv_obj_t *root) {
  lv_obj_t *header = lv_obj_create(root);
  lv_obj_remove_style_all(header);
  lv_obj_set_size(header, LV_PCT(100), AI_CHAT_HEADER_H);
  lv_obj_set_style_pad_left(header, 30, 0);
  lv_obj_set_style_pad_right(header, 22, 0);
  lv_obj_set_style_bg_color(header, lv_color_hex(0x070A0F), 0);
  lv_obj_set_style_bg_opa(header, LV_OPA_COVER, 0);
  lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN,
                        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

  lv_obj_t *title = create_label(header, "小智", app_assets_font_title_40(),
                                 lv_color_hex(0xFFFFFF));
  lv_obj_set_width(title, 140);

  s_status_label = create_label(header, "连接中", app_assets_font_ui_25(),
                                lv_color_hex(0x93A4B8));
  lv_obj_set_flex_grow(s_status_label, 1);
  lv_obj_set_height(s_status_label, 28);
  lv_label_set_long_mode(s_status_label, LV_LABEL_LONG_DOT);

  app_nav_button_create_home(header, LV_ALIGN_DEFAULT, 0, 0, back_clicked_cb,
                             NULL);
}

static void build_orb(lv_obj_t *parent) {
  lv_obj_t *orb_wrap = lv_obj_create(parent);
  lv_obj_remove_style_all(orb_wrap);
  lv_obj_set_size(orb_wrap, AI_CHAT_ORB_PANEL_W, AI_CHAT_PANEL_H);
  lv_obj_remove_flag(orb_wrap, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_pad_top(orb_wrap, 8, 0);
  lv_obj_set_style_pad_bottom(orb_wrap, 8, 0);
  lv_obj_set_style_pad_left(orb_wrap, 0, 0);
  lv_obj_set_style_pad_right(orb_wrap, 0, 0);
  lv_obj_set_style_pad_row(orb_wrap, 12, 0);
  lv_obj_set_flex_flow(orb_wrap, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(orb_wrap, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  attach_talk_events(orb_wrap);

  s_orb = lv_obj_create(orb_wrap);
  lv_obj_remove_style_all(s_orb);
  lv_obj_set_size(s_orb, 178, 178);
  lv_obj_set_style_radius(s_orb, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(s_orb, lv_color_hex(0x0F172A), 0);
  lv_obj_set_style_bg_opa(s_orb, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(s_orb, 6, 0);
  lv_obj_set_style_border_color(s_orb, lv_color_hex(0x64748B), 0);
  lv_obj_set_style_shadow_width(s_orb, 20, 0);
  lv_obj_set_style_shadow_color(s_orb, lv_color_hex(0x1D4ED8), 0);
  lv_obj_set_style_shadow_opa(s_orb, LV_OPA_40, 0);
  lv_obj_remove_flag(s_orb, LV_OBJ_FLAG_SCROLLABLE);
  attach_talk_events(s_orb);

  s_orb_core = lv_obj_create(s_orb);
  lv_obj_remove_style_all(s_orb_core);
  lv_obj_set_size(s_orb_core, 96, 96);
  lv_obj_set_style_radius(s_orb_core, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(s_orb_core, lv_color_hex(0xCBD5E1), 0);
  lv_obj_set_style_bg_opa(s_orb_core, LV_OPA_COVER, 0);
  lv_obj_center(s_orb_core);
  attach_talk_events(s_orb_core);
}

static void build_body(lv_obj_t *root) {
  s_touch_area = lv_obj_create(root);
  lv_obj_remove_style_all(s_touch_area);
  lv_obj_set_width(s_touch_area, LV_PCT(100));
  lv_obj_set_flex_grow(s_touch_area, 1);
  lv_obj_set_style_pad_left(s_touch_area, AI_CHAT_BODY_PAD_X, 0);
  lv_obj_set_style_pad_right(s_touch_area, AI_CHAT_BODY_PAD_X, 0);
  lv_obj_set_style_pad_top(s_touch_area, 12, 0);
  lv_obj_set_style_pad_bottom(s_touch_area, 12, 0);
  lv_obj_set_style_pad_column(s_touch_area, AI_CHAT_BODY_GAP, 0);
  lv_obj_set_flex_flow(s_touch_area, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(s_touch_area, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

  build_orb(s_touch_area);

  lv_obj_t *chat_panel = lv_obj_create(s_touch_area);
  lv_obj_remove_style_all(chat_panel);
  lv_obj_set_size(chat_panel, AI_CHAT_CHAT_PANEL_W, AI_CHAT_PANEL_H);
  style_surface(chat_panel, lv_color_hex(0x0D131C), lv_color_hex(0x26384A));
  lv_obj_set_style_radius(chat_panel, 18, 0);
  lv_obj_set_style_clip_corner(chat_panel, true, 0);

  s_chat_list = lv_obj_create(chat_panel);
  lv_obj_remove_style_all(s_chat_list);
  lv_obj_set_size(s_chat_list, LV_PCT(100), LV_PCT(100));
  lv_obj_set_style_pad_left(s_chat_list, 24, 0);
  lv_obj_set_style_pad_right(s_chat_list, 24, 0);
  lv_obj_set_style_pad_top(s_chat_list, 18, 0);
  lv_obj_set_style_pad_bottom(s_chat_list, 18, 0);
  lv_obj_set_style_pad_row(s_chat_list, 10, 0);
  lv_obj_set_flex_flow(s_chat_list, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(s_chat_list, LV_FLEX_ALIGN_START,
                        LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
  lv_obj_add_flag(s_chat_list, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scroll_dir(s_chat_list, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(s_chat_list, LV_SCROLLBAR_MODE_AUTO);

  s_empty_label = create_label(chat_panel, "暂无对话", app_assets_font_ui_25(),
                               lv_color_hex(0x64748B));
  lv_obj_align(s_empty_label, LV_ALIGN_CENTER, 0, 0);

  render_history();
}

void ai_chat_page_enter(lv_obj_t *parent) {
  if (s_root) {
    ESP_LOGW(TAG, "⚠️ AI聊天页面已存在，跳过重复创建");
    return;
  }

  s_exit_requested = false;
  lv_obj_t *layer = lv_layer_top();
  s_root = lv_obj_create(layer ? layer : parent);
  lv_obj_remove_style_all(s_root);
  lv_obj_set_size(s_root, LV_PCT(100), LV_PCT(100));
  lv_obj_align(s_root, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(s_root, lv_color_hex(0x070A0F), 0);
  lv_obj_set_style_bg_grad_color(s_root, lv_color_hex(0x111827), 0);
  lv_obj_set_style_bg_grad_dir(s_root, LV_GRAD_DIR_HOR, 0);
  lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
  lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(s_root, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(s_root, page_gesture_cb, LV_EVENT_GESTURE, NULL);
  lv_obj_set_flex_flow(s_root, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(s_root, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);

  s_ui_talking = false;
  s_hold_talking = false;
  s_touch_guard_until_ms = lv_tick_get() + 350;
  build_header(s_root);
  build_body(s_root);
  set_visual_state(AI_CHAT_VISUAL_CONNECTING);
  lv_obj_move_foreground(s_root);

  xiaozhi_chat_component_config_t config = {
      .status_cb = component_status_cb,
      .message_cb = component_message_cb,
      .exit_cb = component_exit_cb,
      .user_ctx = NULL,
  };
  esp_err_t ret = xiaozhi_chat_component_start(&config);
  if (ret != ESP_OK) {
    char err_text[96];
    snprintf(err_text, sizeof(err_text), "小智组件启动失败: %s",
             esp_err_to_name(ret));
    set_status_text(err_text);
    ESP_LOGE(TAG, "❌ %s", err_text);
  }

  ESP_LOGI(TAG, "✅ AI聊天页面已创建，使用优化后的横屏布局");
}

void ai_chat_page_exit(void) {
  if (!s_root) {
    return;
  }

  ESP_LOGI(TAG, "🧹 销毁 AI聊天小智主页");
  xiaozhi_chat_component_stop_async();

  lv_obj_t *root = s_root;
  s_root = NULL;
  s_status_label = NULL;
  s_chat_list = NULL;
  s_empty_label = NULL;
  s_orb = NULL;
  s_orb_core = NULL;
  s_touch_area = NULL;
  s_ui_talking = false;
  s_hold_talking = false;
  s_exit_requested = false;
  s_touch_guard_until_ms = 0;
  // 🧹 清空对话历史，防止 stop_async 之后到达的回调将消息追加到下一次会话
  s_history_count = 0;
  lv_obj_delete(root);
}

void ai_chat_page_set_back_cb(void (*cb)(void *user_ctx), void *user_ctx) {
  s_back_cb = cb;
  s_back_user_ctx = user_ctx;
}

void ai_chat_page_show_status(const char *text) {
  if (!text) {
    return;
  }
  if (s_root) {
    char *copy = (char *)calloc(1, strlen(text) + 1);
    if (copy) {
      strcpy(copy, text);
      if (app_page_runtime_lvgl_async_call(apply_status_async, copy) != ESP_OK) {
        free(copy);
      }
    }
  }
}

static void apply_test_press_async(void *arg) {
  LV_UNUSED(arg);
  if (!s_root) {
    return;
  }
  ESP_LOGI(TAG, "🧪 AI聊天触摸闭环: 模拟按下说话区域");
  begin_talk_from_ui(false);
}

static void apply_test_release_async(void *arg) {
  LV_UNUSED(arg);
  if (!s_root) {
    return;
  }
  ESP_LOGI(TAG, "🧪 AI聊天触摸闭环: 模拟松开说话区域");
  end_talk_from_ui();
}

void ai_chat_page_test_press(void) {
  app_page_runtime_lvgl_async_call(apply_test_press_async, NULL);
}

void ai_chat_page_test_release(void) {
  app_page_runtime_lvgl_async_call(apply_test_release_async, NULL);
}
