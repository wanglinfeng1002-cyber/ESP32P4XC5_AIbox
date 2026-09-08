// -*- coding: utf-8 -*-
#include "provision_page.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_assets.h"
#include "app_page_runtime.h"
#include "app_task_manager.h"
#include "app_ui.h"
#include "esp_log.h"
#include "home_weather.h"
#include "lvgl.h"
#include "wifi_config_store.h"
#include "wifi_scanner.h"

static const char *TAG = "provision";

#define APP_UI_SAVED_WIFI_MAX_RETRIES 3

static void provision_apply_font_tree(lv_obj_t *obj, const lv_font_t *font) {
  if (!obj || !font) {
    return;
  }
  if (lv_obj_check_type(obj, &lv_keyboard_class)) {
    lv_obj_set_style_text_font(obj, font, LV_PART_MAIN);
    return;
  }
  lv_obj_set_style_text_font(obj, font, LV_PART_MAIN);
  lv_obj_set_style_text_font(obj, font, LV_PART_ITEMS);
  lv_obj_set_style_text_font(obj, font, LV_PART_TEXTAREA_PLACEHOLDER);
  uint32_t child_count = lv_obj_get_child_count(obj);
  for (uint32_t i = 0; i < child_count; i++) {
    provision_apply_font_tree(lv_obj_get_child(obj, i), font);
  }
}


typedef enum {
  PROV_RIGHT_HINT = 0,    // 占位 "请先选择网络"
  PROV_RIGHT_PASSWORD,    // 选中 SSID 后, 显示密码输入
  PROV_RIGHT_CONNECTING,  // 连接中
  PROV_RIGHT_CONNECTED,   // 连接成功
} prov_right_state_t;

#define PROV_KBD_KEY_COUNT 40

typedef struct {
  const char *lower;
  const char *upper;
  int16_t x;
  int16_t y;
  int16_t w;
  int16_t h;
} prov_kbd_key_spec_t;

typedef struct {
  bool initialized;
  bool has_saved_config;
  bool connecting_saved_config;
  uint8_t saved_connect_retries;
  wifi_config_store_t saved_config;

  // 扫描结果缓存 (LVGL 任务读, 经统一异步入口写, 不需要锁)
  wifi_scanner_scan_result_t last_scan;
  bool has_scan;
  bool is_scanning;
  bool is_connecting;

  int32_t selected_ap;  // -1 = none

  // 密码缓冲 (长度 0..WIFI_CONFIG_STORE_PASSWORD_MAX_LEN)
  char password_buf[WIFI_CONFIG_STORE_PASSWORD_MAX_LEN + 1];
  bool kbd_upper;

  // UI 句柄
  lv_obj_t *panel;
  lv_obj_t *touch_guard;     // 配网面板显示时拦截背景触摸
  lv_obj_t *header_status;   // 顶部状态文字
  lv_obj_t *list_container;  // 左侧滚动列表 (lv_obj scrollable)
  lv_obj_t *list_empty_hint; // 空列表占位
  lv_obj_t *rescan_btn_label;

  lv_obj_t *right_pane;      // 右侧子容器
  lv_obj_t *right_hint;      // 默认占位
  lv_obj_t *right_form;      // 密码输入区 (含键盘)
  lv_obj_t *form_ssid_label; // 已选 SSID
  lv_obj_t *form_pwd_box;    // 密码显示框 (mask)
  lv_obj_t *form_pwd_label;  // 密码 mask 文本
  lv_obj_t *form_kbd;        // 字母键盘容器
  lv_obj_t *kbd_labels[PROV_KBD_KEY_COUNT];
  bool kbd_map_ready;
  bool pwd_placeholder_visible;
} provision_state_t;

static provision_state_t g_prov = {.selected_ap = -1};

static const prov_kbd_key_spec_t kbd_key_specs[PROV_KBD_KEY_COUNT] = {
    {"1", "1", 0, 0, 46, 42},       {"2", "2", 51, 0, 46, 42},
    {"3", "3", 102, 0, 46, 42},     {"4", "4", 153, 0, 46, 42},
    {"5", "5", 204, 0, 46, 42},     {"6", "6", 255, 0, 46, 42},
    {"7", "7", 306, 0, 46, 42},     {"8", "8", 357, 0, 46, 42},
    {"9", "9", 408, 0, 46, 42},     {"0", "0", 459, 0, 46, 42},
    {"q", "Q", 0, 50, 46, 42},      {"w", "W", 51, 50, 46, 42},
    {"e", "E", 102, 50, 46, 42},    {"r", "R", 153, 50, 46, 42},
    {"t", "T", 204, 50, 46, 42},    {"y", "Y", 255, 50, 46, 42},
    {"u", "U", 306, 50, 46, 42},    {"i", "I", 357, 50, 46, 42},
    {"o", "O", 408, 50, 46, 42},    {"p", "P", 459, 50, 46, 42},
    {"a", "A", 25, 100, 46, 42},    {"s", "S", 76, 100, 46, 42},
    {"d", "D", 127, 100, 46, 42},   {"f", "F", 178, 100, 46, 42},
    {"g", "G", 229, 100, 46, 42},   {"h", "H", 280, 100, 46, 42},
    {"j", "J", 331, 100, 46, 42},   {"k", "K", 382, 100, 46, 42},
    {"l", "L", 433, 100, 46, 42},   {"ABC", "abc", 0, 150, 64, 42},
    {"z", "Z", 69, 150, 43, 42},    {"x", "X", 117, 150, 43, 42},
    {"c", "C", 165, 150, 43, 42},   {"v", "V", 213, 150, 43, 42},
    {"b", "B", 261, 150, 43, 42},   {"n", "N", 309, 150, 43, 42},
    {"m", "M", 357, 150, 43, 42},   {"退格", "退格", 405, 150, 100, 42},
    {"空格", "空格", 0, 200, 350, 42}, {"确定", "确定", 358, 200, 147, 42},
};

// 前向声明
static void prov_render_list(void);
bool provision_page_is_visible(void);
static void prov_show_right(prov_right_state_t state);
static void prov_set_status(const char *text, lv_color_t color);
static void prov_update_pwd_display(void);
static void prov_set_kbd_map(bool upper);
static void prov_handle_kbd_key(const char *txt);
static void prov_absorb_background_event(lv_event_t *e);
static lv_obj_t *prov_create_kbd_key(lv_obj_t *parent,
                                     const prov_kbd_key_spec_t *spec,
                                     uint32_t index);
static void prov_on_ap_clicked(lv_event_t *e);
static void prov_on_rescan_clicked(lv_event_t *e);
static void prov_on_close_clicked(lv_event_t *e);
static void prov_on_kbd_clicked(lv_event_t *e);
static void prov_on_wifi_event_async(void *user_data);
static void prov_on_wifi_event(wifi_scanner_event_t evt, const void *data,
                               void *user_ctx);

// ----------------------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------------------

static lv_obj_t *provision_create_panel_label(lv_obj_t *parent, const char *text,
                                          const lv_font_t *font,
                                          lv_color_t color, int32_t x,
                                          int32_t y, int32_t w, int32_t h) {
  lv_obj_t *label = lv_label_create(parent);
  lv_obj_set_pos(label, x, y);
  lv_obj_set_size(label, w, h);
  lv_obj_set_style_bg_opa(label, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_text_color(label, color, LV_PART_MAIN);
  lv_obj_set_style_text_font(label, font, LV_PART_MAIN);
  lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
  lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
  lv_label_set_text_static(label, text);
  return label;
}

static lv_obj_t *provision_create_glass_block(lv_obj_t *parent, int32_t x,
                                          int32_t y, int32_t w, int32_t h) {
  lv_obj_t *block = lv_obj_create(parent);
  lv_obj_set_pos(block, x, y);
  lv_obj_set_size(block, w, h);
  lv_obj_remove_flag(block, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(block, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(block, LV_OPA_30, LV_PART_MAIN);
  lv_obj_set_style_radius(block, 16, LV_PART_MAIN);
  lv_obj_set_style_border_width(block, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(block, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_border_opa(block, 28, LV_PART_MAIN);
  lv_obj_set_style_pad_all(block, 0, LV_PART_MAIN);
  return block;
}

static lv_obj_t *provision_create_panel_button(lv_obj_t *parent, const char *text,
                                           int32_t x, int32_t y, int32_t w,
                                           int32_t h, lv_color_t bg_color) {
  lv_obj_t *button = lv_button_create(parent);
  lv_obj_set_pos(button, x, y);
  lv_obj_set_size(button, w, h);
  lv_obj_set_style_bg_color(button, bg_color, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(button, LV_OPA_70, LV_PART_MAIN);
  lv_obj_set_style_radius(button, 14, LV_PART_MAIN);
  lv_obj_set_style_border_width(button, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(button, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_border_opa(button, 28, LV_PART_MAIN);
  lv_obj_set_style_shadow_width(button, 0, LV_PART_MAIN);

  lv_obj_t *label = lv_label_create(button);
  lv_obj_center(label);
  lv_obj_set_style_text_font(label, app_assets_font_ui_25(), LV_PART_MAIN);
  lv_obj_set_style_text_color(label, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_label_set_text_static(label, text);
  return button;
}

// 信号强度 -> 1..4 段
static int rssi_to_bars(int8_t rssi) {
  if (rssi >= -55) return 4;
  if (rssi >= -65) return 3;
  if (rssi >= -75) return 2;
  return 1;
}

// 加密标签
static const char *auth_to_text(uint8_t auth) {
  // wifi_auth_mode_t: 0=OPEN
  return (auth == 0) ? "开放" : "加密";
}
bool provision_page_is_visible(void) {
  return g_prov.panel && !lv_obj_has_flag(g_prov.panel, LV_OBJ_FLAG_HIDDEN);
}

static void prov_absorb_background_event(lv_event_t *e) {
  lv_event_code_t code = lv_event_get_code(e);
  if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING ||
      code == LV_EVENT_RELEASED || code == LV_EVENT_CLICKED ||
      code == LV_EVENT_GESTURE || code == LV_EVENT_SCROLL_BEGIN ||
      code == LV_EVENT_SCROLL || code == LV_EVENT_SCROLL_END) {
    lv_event_stop_bubbling(e);
    if (code == LV_EVENT_GESTURE) {
      lv_indev_t *indev = lv_indev_active();
      if (indev) {
        lv_dir_t dir = lv_indev_get_gesture_dir(indev);
        if (dir == LV_DIR_TOP || dir == LV_DIR_BOTTOM) {
          ESP_LOGI(TAG, "🖱️ 配网页%s滑返回主页面",
                   dir == LV_DIR_TOP ? "上" : "下");
          app_task_manager_request_switch(APP_PAGE_HOME);
        }
        lv_indev_wait_release(indev);
      }
    }
  }
}

static void provision_page_set_visible(bool visible) {
  if (!g_prov.panel) {
    return;
  }
  if (visible) {
    if (g_prov.touch_guard) {
      lv_obj_remove_flag(g_prov.touch_guard, LV_OBJ_FLAG_HIDDEN);
      lv_obj_move_foreground(g_prov.touch_guard);
    }
    lv_obj_remove_flag(g_prov.panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(g_prov.panel);
  } else {
    lv_obj_add_flag(g_prov.panel, LV_OBJ_FLAG_HIDDEN);
    if (g_prov.touch_guard) {
      lv_obj_add_flag(g_prov.touch_guard, LV_OBJ_FLAG_HIDDEN);
    }
    app_ui_home_labels_move_foreground();
  }
}
void provision_page_enter(void *ctx) {
  LV_UNUSED(ctx);
  provision_page_set_visible(true);
  if (!g_prov.has_scan && !g_prov.is_scanning) {
    wifi_scanner_start_scan();
  }
}

void provision_page_exit(void *ctx) {
  LV_UNUSED(ctx);
  provision_page_set_visible(false);
}
static void prov_set_status(const char *text, lv_color_t color) {
  if (!g_prov.header_status) return;
  lv_obj_set_style_text_color(g_prov.header_status, color, LV_PART_MAIN);
  lv_label_set_text(g_prov.header_status, text);
}

// ----------------------------------------------------------------------------
// Right pane mode switch
// ----------------------------------------------------------------------------

static void prov_show_right(prov_right_state_t state) {
  if (!g_prov.right_hint || !g_prov.right_form) return;

  bool show_form = (state == PROV_RIGHT_PASSWORD ||
                    state == PROV_RIGHT_CONNECTING ||
                    state == PROV_RIGHT_CONNECTED);
  if (show_form) {
    lv_obj_add_flag(g_prov.right_hint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(g_prov.right_form, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_remove_flag(g_prov.right_hint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(g_prov.right_form, LV_OBJ_FLAG_HIDDEN);
  }

  // 连接中 / 已连 时禁用键盘交互
  if (g_prov.form_kbd) {
    uint32_t child_count = lv_obj_get_child_count(g_prov.form_kbd);
    if (state == PROV_RIGHT_CONNECTING || state == PROV_RIGHT_CONNECTED) {
      lv_obj_add_state(g_prov.form_kbd, LV_STATE_DISABLED);
      for (uint32_t i = 0; i < child_count; i++) {
        lv_obj_add_state(lv_obj_get_child(g_prov.form_kbd, i),
                         LV_STATE_DISABLED);
      }
    } else {
      lv_obj_remove_state(g_prov.form_kbd, LV_STATE_DISABLED);
      for (uint32_t i = 0; i < child_count; i++) {
        lv_obj_remove_state(lv_obj_get_child(g_prov.form_kbd, i),
                            LV_STATE_DISABLED);
      }
    }
  }
}

// ----------------------------------------------------------------------------
// Password mask display
// ----------------------------------------------------------------------------

static void prov_update_pwd_display(void) {
  if (!g_prov.form_pwd_label) return;
  size_t len = strlen(g_prov.password_buf);
  if (len == 0) {
    if (!g_prov.pwd_placeholder_visible) {
      lv_obj_set_style_text_color(g_prov.form_pwd_label, lv_color_hex(0x6B7385),
                                  LV_PART_MAIN);
      g_prov.pwd_placeholder_visible = true;
    }
    lv_label_set_text(g_prov.form_pwd_label, "请输入密码");
    return;
  }
  // 显示"●"× len, 末尾留 1 位明文便于核对
  static char buf[64];
  size_t out = 0;
  for (size_t i = 0; i < len && out < sizeof(buf) - 4; i++) {
    if (i + 1 == len) {
      buf[out++] = g_prov.password_buf[i];  // 末位明文
    } else {
      // UTF-8 黑圆 ● 占 3 字节
      buf[out++] = (char)0xE2;
      buf[out++] = (char)0x97;
      buf[out++] = (char)0x8F;
    }
  }
  buf[out] = '\0';
  if (g_prov.pwd_placeholder_visible) {
    lv_obj_set_style_text_color(g_prov.form_pwd_label, lv_color_hex(0xFFFFFF),
                                LV_PART_MAIN);
    g_prov.pwd_placeholder_visible = false;
  }
  lv_label_set_text(g_prov.form_pwd_label, buf);
}

// ----------------------------------------------------------------------------
// QWERTY keypad event
// ----------------------------------------------------------------------------

static void prov_set_kbd_map(bool upper) {
  if (!g_prov.form_kbd) return;
  if (g_prov.kbd_map_ready && g_prov.kbd_upper == upper) return;
  g_prov.kbd_upper = upper;
  g_prov.kbd_map_ready = true;
  for (uint32_t i = 0; i < PROV_KBD_KEY_COUNT; i++) {
    if (g_prov.kbd_labels[i]) {
      lv_label_set_text_static(g_prov.kbd_labels[i],
                               upper ? kbd_key_specs[i].upper
                                     : kbd_key_specs[i].lower);
    }
  }
}

static void prov_handle_kbd_key(const char *txt) {
  if (!txt) return;

  if (strcmp(txt, "ABC") == 0 || strcmp(txt, "abc") == 0) {
    prov_set_kbd_map(!g_prov.kbd_upper);
    return;
  }

  if (strcmp(txt, "退格") == 0) {
    size_t len = strlen(g_prov.password_buf);
    if (len > 0) g_prov.password_buf[len - 1] = '\0';
    prov_update_pwd_display();
    return;
  }

  if (strcmp(txt, "确定") == 0) {
    if (g_prov.selected_ap < 0 ||
        g_prov.selected_ap >= (int32_t)g_prov.last_scan.count) {
      return;
    }
    const wifi_scanner_ap_t *ap = &g_prov.last_scan.aps[g_prov.selected_ap];
    if (ap->auth_mode != 0 && g_prov.password_buf[0] == '\0') {
      prov_set_status("请先输入密码", lv_color_hex(0xFFD27A));
      return;
    }
    ESP_LOGI(TAG, "🔗 用户确认连接: %s", ap->ssid);
    g_prov.is_connecting = true;
    g_prov.connecting_saved_config = false;
    prov_show_right(PROV_RIGHT_CONNECTING);
    char hint[80];
    snprintf(hint, sizeof(hint), "正在连接 %s ...", ap->ssid);
    prov_set_status(hint, lv_color_hex(0x7FDEFF));
    wifi_scanner_connect(ap->ssid, g_prov.password_buf);
    return;
  }

  char ch = '\0';
  if (strcmp(txt, "空格") == 0) {
    ch = ' ';
  } else if (txt[0] != '\0' && txt[1] == '\0') {
    ch = txt[0];
  }

  if (ch != '\0') {
    size_t len = strlen(g_prov.password_buf);
    if (len < WIFI_CONFIG_STORE_PASSWORD_MAX_LEN) {
      g_prov.password_buf[len] = ch;
      g_prov.password_buf[len + 1] = '\0';
      prov_update_pwd_display();
    }
  }
}

static void prov_on_kbd_clicked(lv_event_t *e) {
  lv_event_code_t code = lv_event_get_code(e);
  if (code != LV_EVENT_CLICKED) return;
  lv_event_stop_bubbling(e);
  lv_obj_t *btn = lv_event_get_target_obj(e);
  lv_obj_t *label = lv_obj_get_child(btn, 0);
  if (!label) return;
  const char *txt = lv_label_get_text(label);
  prov_handle_kbd_key(txt);
}

static lv_obj_t *prov_create_kbd_key(lv_obj_t *parent,
                                     const prov_kbd_key_spec_t *spec,
                                     uint32_t index) {
  lv_obj_t *button = lv_button_create(parent);
  lv_obj_set_pos(button, spec->x, spec->y);
  lv_obj_set_size(button, spec->w, spec->h);
  lv_obj_remove_flag(button, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(button, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(button, LV_OPA_20, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(button, LV_OPA_50, LV_PART_MAIN | LV_STATE_PRESSED);
  lv_obj_set_style_bg_opa(button, LV_OPA_10, LV_PART_MAIN | LV_STATE_DISABLED);
  lv_obj_set_style_radius(button, 12, LV_PART_MAIN);
  lv_obj_set_style_border_width(button, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(button, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_border_opa(button, 26, LV_PART_MAIN);
  lv_obj_set_style_shadow_width(button, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(button, 0, LV_PART_MAIN);

  lv_obj_t *label = lv_label_create(button);
  lv_obj_center(label);
  lv_obj_set_style_text_font(label, app_assets_font_ui_25(), LV_PART_MAIN);
  lv_obj_set_style_text_color(label, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_label_set_text_static(label, spec->lower);
  g_prov.kbd_labels[index] = label;

  lv_obj_add_event_cb(button, prov_on_kbd_clicked, LV_EVENT_CLICKED, NULL);
  return button;
}

// ----------------------------------------------------------------------------
// SSID 列表渲染
// ----------------------------------------------------------------------------

static void prov_on_ap_clicked(lv_event_t *e) {
  int32_t idx = (int32_t)(intptr_t)lv_event_get_user_data(e);
  if (idx < 0 || idx >= (int32_t)g_prov.last_scan.count) return;

  g_prov.selected_ap = idx;
  g_prov.password_buf[0] = '\0';
  prov_set_kbd_map(false);
  g_prov.is_connecting = false;

  const wifi_scanner_ap_t *ap = &g_prov.last_scan.aps[idx];
  ESP_LOGI(TAG, "👆 选中: %s (rssi=%d auth=%u)", ap->ssid, ap->rssi,
           ap->auth_mode);

  static char ssid_line[80];
  if (ap->auth_mode == 0) {
    snprintf(ssid_line, sizeof(ssid_line), "○  %s", ap->ssid);
  } else {
    snprintf(ssid_line, sizeof(ssid_line), "●  %s", ap->ssid);
  }
  if (g_prov.form_ssid_label) {
    lv_label_set_text(g_prov.form_ssid_label, ssid_line);
  }
  prov_update_pwd_display();
  prov_show_right(PROV_RIGHT_PASSWORD);

  // 开放网络可直接连接, 用户点 OK 提交
  if (ap->auth_mode == 0) {
    prov_set_status("开放网络, 无需密码, 按确定直接连接",
                    lv_color_hex(0x7FDEFF));
  } else {
    prov_set_status("请输入密码后按确定连接", lv_color_hex(0x7FDEFF));
  }
}

static lv_obj_t *prov_create_ap_row(lv_obj_t *parent, const wifi_scanner_ap_t *ap,
                                    int32_t index) {
  lv_obj_t *row = lv_button_create(parent);
  lv_obj_set_size(row, lv_pct(100), 56);
  lv_obj_set_style_bg_color(row, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(row, LV_OPA_10, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(row, LV_OPA_30, LV_PART_MAIN | LV_STATE_PRESSED);
  lv_obj_set_style_radius(row, 12, LV_PART_MAIN);
  lv_obj_set_style_border_width(row, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_left(row, 14, LV_PART_MAIN);
  lv_obj_set_style_pad_right(row, 14, LV_PART_MAIN);
  lv_obj_set_style_pad_top(row, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_bottom(row, 0, LV_PART_MAIN);
  lv_obj_set_style_shadow_width(row, 0, LV_PART_MAIN);

  // 锁标记: ● 加密 / ○ 开放 (这两个字符在 hs20 里可用)
  lv_obj_t *lock = lv_label_create(row);
  lv_obj_align(lock, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_set_style_text_color(lock,
                              ap->auth_mode == 0 ? lv_color_hex(0x7FDEFF)
                                                 : lv_color_hex(0xFFD27A),
                              LV_PART_MAIN);
  lv_obj_set_style_text_font(lock, app_assets_font_ui_25(), LV_PART_MAIN);
  lv_label_set_text_static(lock, ap->auth_mode == 0 ? "○" : "●");

  // SSID
  lv_obj_t *name = lv_label_create(row);
  lv_obj_align(name, LV_ALIGN_LEFT_MID, 28, 0);
  lv_obj_set_size(name, 280, 24);
  lv_obj_set_style_text_color(name, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_text_font(name, app_assets_font_ui_25(), LV_PART_MAIN);
  lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
  lv_label_set_text(name, ap->ssid);

  // 信号强度: 用 ★/☆ 组合 (这两字符在 hs20 字体里)
  static const char *bars_text[] = {"★☆☆☆", "★★☆☆", "★★★☆", "★★★★"};
  int bars = rssi_to_bars(ap->rssi);
  lv_obj_t *sig = lv_label_create(row);
  lv_obj_align(sig, LV_ALIGN_RIGHT_MID, -56, 0);
  lv_obj_set_style_text_color(sig,
                              bars >= 3 ? lv_color_hex(0x7FDEFF)
                                        : lv_color_hex(0xB9C2D4),
                              LV_PART_MAIN);
  lv_obj_set_style_text_font(sig, app_assets_font_ui_25(), LV_PART_MAIN);
  lv_label_set_text_static(sig, bars_text[bars - 1]);

  // RSSI 数值
  static char rssi_str[16];
  snprintf(rssi_str, sizeof(rssi_str), "%d", ap->rssi);
  lv_obj_t *rssi = lv_label_create(row);
  lv_obj_align(rssi, LV_ALIGN_RIGHT_MID, 0, 0);
  lv_obj_set_style_text_color(rssi, lv_color_hex(0x8F9AAF), LV_PART_MAIN);
  lv_obj_set_style_text_font(rssi, app_assets_font_ui_25(), LV_PART_MAIN);
  lv_label_set_text(rssi, rssi_str);

  lv_obj_add_event_cb(row, prov_on_ap_clicked, LV_EVENT_CLICKED,
                      (void *)(intptr_t)index);
  (void)auth_to_text;  // suppress unused warning
  return row;
}

static void prov_render_list(void) {
  if (!g_prov.list_container) return;

  lv_obj_clean(g_prov.list_container);

  if (g_prov.last_scan.count == 0) {
    lv_obj_t *empty = lv_label_create(g_prov.list_container);
    lv_obj_set_style_text_color(empty, lv_color_hex(0x8F9AAF), LV_PART_MAIN);
    lv_obj_set_style_text_font(empty, app_assets_font_ui_25(), LV_PART_MAIN);
    lv_obj_align(empty, LV_ALIGN_TOP_MID, 0, 60);
    lv_label_set_text_static(empty,
                             g_prov.is_scanning ? "扫描中..."
                                                : "未发现可用网络");
    return;
  }

  for (size_t i = 0; i < g_prov.last_scan.count; i++) {
    prov_create_ap_row(g_prov.list_container, &g_prov.last_scan.aps[i],
                       (int32_t)i);
  }
}

// ----------------------------------------------------------------------------
// Buttons
// ----------------------------------------------------------------------------

static void prov_on_rescan_clicked(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (g_prov.is_scanning) return;
  ESP_LOGI(TAG, "🔄 用户触发重新扫描");
  prov_set_status("扫描中...", lv_color_hex(0x7FDEFF));
  g_prov.selected_ap = -1;
  g_prov.password_buf[0] = '\0';
  prov_show_right(PROV_RIGHT_HINT);
  wifi_scanner_start_scan();
}

static void prov_on_close_clicked(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  app_task_manager_request_switch(APP_PAGE_HOME);
}

static void app_ui_wifi_icon_cb(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  ESP_LOGI(TAG, "📡 点击 Wi-Fi 图标, 打开配网面板");
  app_task_manager_request_switch(APP_PAGE_PROVISION);
}

// ----------------------------------------------------------------------------
// Wi-Fi 事件 -> UI (跨任务边界, 必须走统一异步入口)
// ----------------------------------------------------------------------------

typedef struct {
  wifi_scanner_event_t evt;
  // 为简化, 扫描结果走全局 g_prov.last_scan, IP 走静态 buffer
} prov_async_payload_t;

static char s_last_ip[16];

static void prov_on_wifi_event_async(void *user_data) {
  // 已在 LVGL 任务上下文
  prov_async_payload_t *p = (prov_async_payload_t *)user_data;
  if (!app_page_runtime_lvgl_lock(0)) {
    free(p);
    return;
  }

  switch (p->evt) {
    case WIFI_SCANNER_EVT_SCAN_STARTED:
      g_prov.is_scanning = true;
      prov_set_status("扫描中...", lv_color_hex(0x7FDEFF));
      prov_render_list();
      break;
    case WIFI_SCANNER_EVT_SCAN_DONE: {
      g_prov.is_scanning = false;
      g_prov.has_scan = true;
      char buf[64];
      if (g_prov.last_scan.count == 0) {
        snprintf(buf, sizeof(buf), "未发现可用网络, 可点击重新扫描");
        prov_set_status(buf, lv_color_hex(0xFFD27A));
      } else {
        snprintf(buf, sizeof(buf), "找到 %zu 个网络, 请选择",
                 g_prov.last_scan.count);
        prov_set_status(buf, lv_color_hex(0x7FDEFF));
      }
      prov_render_list();
      break;
    }
    case WIFI_SCANNER_EVT_SCAN_FAILED:
      g_prov.is_scanning = false;
      prov_set_status("扫描失败, 检查 C6 协处理器",
                      lv_color_hex(0xFF9B9B));
      break;
    case WIFI_SCANNER_EVT_CONNECTING:
      // 状态文字已在按下确定时更新
      break;
    case WIFI_SCANNER_EVT_CONNECTED: {
      g_prov.is_connecting = false;
      g_prov.connecting_saved_config = false;
      char buf[80];
      snprintf(buf, sizeof(buf), "已连接, IP=%s", s_last_ip);
      prov_set_status(buf, lv_color_hex(0x7FDEFF));
      prov_show_right(PROV_RIGHT_CONNECTED);
      // 写入 NVS
      if (g_prov.selected_ap >= 0 &&
          g_prov.selected_ap < (int32_t)g_prov.last_scan.count) {
        const wifi_scanner_ap_t *ap = &g_prov.last_scan.aps[g_prov.selected_ap];
        wifi_config_store_save(ap->ssid, g_prov.password_buf);
      }
      // 首次联网: 启动 SNTP + 天气服务 (再次连接时 s_services_started 已 true)
      home_weather_start_services_once();
      app_task_manager_request_switch(APP_PAGE_HOME);
      break;
    }
    case WIFI_SCANNER_EVT_CONNECT_FAILED:
      g_prov.is_connecting = false;
      if (g_prov.connecting_saved_config) {
        if (g_prov.saved_connect_retries < APP_UI_SAVED_WIFI_MAX_RETRIES) {
          g_prov.saved_connect_retries++;
          g_prov.is_connecting = true;
          ESP_LOGW(TAG, "⚠️ 已保存 Wi-Fi 自动连接失败, 第 %u/%u 次重试: %s",
                   (unsigned)g_prov.saved_connect_retries,
                   (unsigned)APP_UI_SAVED_WIFI_MAX_RETRIES,
                   g_prov.saved_config.ssid);
          char retry_hint[96];
          snprintf(retry_hint, sizeof(retry_hint),
                   "自动连接失败, 正在重试 %u/%u",
                   (unsigned)g_prov.saved_connect_retries,
                   (unsigned)APP_UI_SAVED_WIFI_MAX_RETRIES);
          prov_set_status(retry_hint, lv_color_hex(0xFFD27A));
          wifi_scanner_connect(g_prov.saved_config.ssid,
                               g_prov.saved_config.password);
          break;
        }
        g_prov.connecting_saved_config = false;
        g_prov.saved_connect_retries = 0;
        g_prov.selected_ap = -1;
        g_prov.password_buf[0] = '\0';
        app_task_manager_request_switch(APP_PAGE_PROVISION);
        prov_show_right(PROV_RIGHT_HINT);
        prov_set_status("保存的 Wi-Fi 连接失败, 请重新选择网络",
                        lv_color_hex(0xFF9B9B));
        if (!g_prov.is_scanning) {
          wifi_scanner_start_scan();
        }
      } else {
        prov_set_status("连接失败, 请检查密码后重试",
                        lv_color_hex(0xFF9B9B));
        prov_show_right(PROV_RIGHT_PASSWORD);
      }
      break;
    case WIFI_SCANNER_EVT_DISCONNECTED:
      prov_set_status("已断开", lv_color_hex(0xFFD27A));
      break;
  }

  app_page_runtime_lvgl_unlock();
  free(p);
}

static void prov_on_wifi_event(wifi_scanner_event_t evt, const void *data,
                               void *user_ctx) {
  // 此回调在 wifi 事件任务里, 不能直接调 LVGL API
  if (evt == WIFI_SCANNER_EVT_SCAN_DONE && data) {
    // 拷贝结果到全局缓存 (UI 线程读)
    memcpy(&g_prov.last_scan, data, sizeof(wifi_scanner_scan_result_t));
  } else if (evt == WIFI_SCANNER_EVT_CONNECTED && data) {
    strncpy(s_last_ip, (const char *)data, sizeof(s_last_ip) - 1);
    s_last_ip[sizeof(s_last_ip) - 1] = '\0';
  }
  prov_async_payload_t *payload = calloc(1, sizeof(*payload));
  if (!payload) {
    ESP_LOGE(TAG, "❌ 分配配网页异步事件失败");
    return;
  }
  payload->evt = evt;
  if (app_page_runtime_lvgl_async_call(prov_on_wifi_event_async, payload) !=
      ESP_OK) {
    free(payload);
  }
}

// ----------------------------------------------------------------------------
// 面板搭建
// ----------------------------------------------------------------------------

void provision_page_init_ui(void) {
  lv_obj_t *panel = objects.panel1;
  if (!panel) {
    ESP_LOGW(TAG, "⚠️ 未找到 panel1, 跳过面板装修");
    return;
  }
  g_prov.panel = panel;

  lv_obj_t *screen = lv_obj_get_parent(panel);
  if (!screen) {
    screen = lv_screen_active();
  }
  if (!g_prov.touch_guard) {
    g_prov.touch_guard = lv_obj_create(screen);
    lv_obj_remove_style_all(g_prov.touch_guard);
    lv_obj_set_pos(g_prov.touch_guard, 0, 0);
    lv_obj_set_size(g_prov.touch_guard, 1280, 452);
    lv_obj_remove_flag(g_prov.touch_guard, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(g_prov.touch_guard, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(g_prov.touch_guard, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(g_prov.touch_guard, prov_absorb_background_event,
                        LV_EVENT_ALL, NULL);
  }

  // 玻璃面板: 1100x432, 在 1280x452 横屏上水平居中
  lv_obj_set_pos(panel, 90, 10);
  lv_obj_set_size(panel, 1100, 432);
  lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(panel, prov_absorb_background_event, LV_EVENT_ALL, NULL);
  lv_obj_set_style_bg_color(panel, lv_color_hex(0x0E1117), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(panel, LV_OPA_90, LV_PART_MAIN);
  lv_obj_set_style_radius(panel, 28, LV_PART_MAIN);
  lv_obj_set_style_clip_corner(panel, true, LV_PART_MAIN);
  lv_obj_set_style_border_width(panel, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(panel, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_border_opa(panel, 38, LV_PART_MAIN);
  lv_obj_set_style_shadow_width(panel, 38, LV_PART_MAIN);
  lv_obj_set_style_shadow_color(panel, lv_color_hex(0x06080D), LV_PART_MAIN);
  lv_obj_set_style_shadow_opa(panel, LV_OPA_70, LV_PART_MAIN);
  lv_obj_set_style_shadow_offset_y(panel, 12, LV_PART_MAIN);
  lv_obj_set_style_pad_all(panel, 0, LV_PART_MAIN);

  // ──── 顶部标题栏 (y=0..56) ────
  // Wi-Fi 装饰图标
  if (objects.image_weather_2) {
    lv_obj_set_parent(objects.image_weather_2, panel);
    lv_obj_set_pos(objects.image_weather_2, 24, 14);
    lv_obj_set_style_image_opa(objects.image_weather_2, 220, LV_PART_MAIN);
  }
  // 标题 (与图标拉开间距, x 由 64 调到 96)
  if (objects.label_status_1) {
    lv_obj_set_pos(objects.label_status_1, 96, 18);
    lv_obj_set_size(objects.label_status_1, 200, 28);
    lv_obj_set_style_bg_opa(objects.label_status_1, LV_OPA_TRANSP,
                            LV_PART_MAIN);
    lv_obj_set_style_text_color(objects.label_status_1, lv_color_hex(0xFFFFFF),
                                LV_PART_MAIN);
    lv_obj_set_style_text_font(objects.label_status_1, app_assets_font_ui_25(),
                               LV_PART_MAIN);
    lv_obj_set_style_text_align(objects.label_status_1, LV_TEXT_ALIGN_LEFT,
                                LV_PART_MAIN);
    lv_label_set_text_static(objects.label_status_1, "配网设置");
  }
  // 顶部状态文字 (动态), 起点跟随标题右移
  g_prov.header_status =
      provision_create_panel_label(panel, "等待扫描...", app_assets_font_ui_25(),
                               lv_color_hex(0xB9C2D4), 320, 18, 660, 28);
  lv_obj_set_style_text_align(g_prov.header_status, LV_TEXT_ALIGN_LEFT,
                              LV_PART_MAIN);
  // 关闭 X (右上)
  lv_obj_t *close_btn = provision_create_panel_button(
      panel, "关闭", 1000, 12, 80, 36, lv_color_hex(0x2A303A));
  lv_obj_add_event_cb(close_btn, prov_on_close_clicked, LV_EVENT_CLICKED, NULL);

  // ──── 左侧分栏 (x=20..520, y=64..420) ────
  provision_create_panel_label(panel, "可用网络", app_assets_font_ui_25(),
                           lv_color_hex(0xB9C2D4), 32, 64, 200, 24);

  // 列表容器 (滚动)
  g_prov.list_container = lv_obj_create(panel);
  lv_obj_set_pos(g_prov.list_container, 20, 96);
  lv_obj_set_size(g_prov.list_container, 500, 280);
  lv_obj_set_style_bg_color(g_prov.list_container, lv_color_hex(0x1A1F29),
                            LV_PART_MAIN);
  lv_obj_set_style_bg_opa(g_prov.list_container, LV_OPA_60, LV_PART_MAIN);
  lv_obj_set_style_radius(g_prov.list_container, 18, LV_PART_MAIN);
  lv_obj_set_style_border_width(g_prov.list_container, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(g_prov.list_container, lv_color_hex(0xFFFFFF),
                                LV_PART_MAIN);
  lv_obj_set_style_border_opa(g_prov.list_container, 24, LV_PART_MAIN);
  lv_obj_set_style_pad_all(g_prov.list_container, 8, LV_PART_MAIN);
  lv_obj_set_style_pad_row(g_prov.list_container, 6, LV_PART_MAIN);
  lv_obj_set_flex_flow(g_prov.list_container, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_scroll_dir(g_prov.list_container, LV_DIR_VER);

  // 重新扫描按钮
  lv_obj_t *rescan_btn = provision_create_panel_button(
      panel, "重新扫描", 20, 384, 500, 32, lv_color_hex(0x1C7FA6));
  lv_obj_add_event_cb(rescan_btn, prov_on_rescan_clicked, LV_EVENT_CLICKED,
                      NULL);

  // ──── 中间分隔线 ────
  lv_obj_t *sep = lv_obj_create(panel);
  lv_obj_set_pos(sep, 540, 64);
  lv_obj_set_size(sep, 1, 352);
  lv_obj_set_style_bg_color(sep, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(sep, 24, LV_PART_MAIN);
  lv_obj_set_style_border_width(sep, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(sep, 0, LV_PART_MAIN);

  // ──── 右侧分栏 (x=556..1080, y=64..420) ────
  // 默认占位
  g_prov.right_hint = lv_obj_create(panel);
  lv_obj_set_pos(g_prov.right_hint, 556, 64);
  lv_obj_set_size(g_prov.right_hint, 524, 352);
  lv_obj_remove_flag(g_prov.right_hint, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_opa(g_prov.right_hint, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_border_width(g_prov.right_hint, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(g_prov.right_hint, 0, LV_PART_MAIN);
  lv_obj_t *hint_label = lv_label_create(g_prov.right_hint);
  lv_obj_set_style_text_color(hint_label, lv_color_hex(0x8F9AAF), LV_PART_MAIN);
  lv_obj_set_style_text_font(hint_label, app_assets_font_ui_25(), LV_PART_MAIN);
  lv_obj_align(hint_label, LV_ALIGN_CENTER, 0, -20);
  lv_label_set_text_static(hint_label, "请先在左侧选择 Wi-Fi");

  // 密码 + 键盘表单 (默认隐藏)
  g_prov.right_form = lv_obj_create(panel);
  lv_obj_set_pos(g_prov.right_form, 556, 64);
  lv_obj_set_size(g_prov.right_form, 524, 352);
  lv_obj_remove_flag(g_prov.right_form, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_opa(g_prov.right_form, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_border_width(g_prov.right_form, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(g_prov.right_form, 0, LV_PART_MAIN);
  lv_obj_add_flag(g_prov.right_form, LV_OBJ_FLAG_HIDDEN);

  // 已选 SSID 标签
  g_prov.form_ssid_label = lv_label_create(g_prov.right_form);
  lv_obj_set_pos(g_prov.form_ssid_label, 8, 0);
  lv_obj_set_size(g_prov.form_ssid_label, 510, 26);
  lv_obj_set_style_text_color(g_prov.form_ssid_label, lv_color_hex(0xFFFFFF),
                              LV_PART_MAIN);
  lv_obj_set_style_text_font(g_prov.form_ssid_label, app_assets_font_ui_25(),
                             LV_PART_MAIN);
  lv_label_set_long_mode(g_prov.form_ssid_label, LV_LABEL_LONG_DOT);
  lv_label_set_text_static(g_prov.form_ssid_label, "");

  // 密码 mask 框
  g_prov.form_pwd_box =
      provision_create_glass_block(g_prov.right_form, 8, 36, 510, 44);
  g_prov.form_pwd_label = lv_label_create(g_prov.form_pwd_box);
  lv_obj_set_pos(g_prov.form_pwd_label, 14, 10);
  lv_obj_set_size(g_prov.form_pwd_label, 482, 24);
  lv_obj_set_style_text_font(g_prov.form_pwd_label, app_assets_font_ui_25(),
                             LV_PART_MAIN);
  lv_label_set_long_mode(g_prov.form_pwd_label, LV_LABEL_LONG_DOT);
  prov_update_pwd_display();

  // 独立按键键盘: 单键点击只重绘当前按键, 比整体 buttonmatrix 更流畅
  g_prov.form_kbd = lv_obj_create(g_prov.right_form);
  lv_obj_set_pos(g_prov.form_kbd, 8, 92);
  lv_obj_set_size(g_prov.form_kbd, 510, 252);
  lv_obj_set_style_bg_opa(g_prov.form_kbd, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_border_width(g_prov.form_kbd, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(g_prov.form_kbd, 0, LV_PART_MAIN);
  lv_obj_remove_flag(g_prov.form_kbd, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(g_prov.form_kbd, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(g_prov.form_kbd, prov_absorb_background_event,
                      LV_EVENT_ALL, NULL);
  memset(g_prov.kbd_labels, 0, sizeof(g_prov.kbd_labels));
  g_prov.kbd_map_ready = false;
  for (uint32_t i = 0; i < PROV_KBD_KEY_COUNT; i++) {
    prov_create_kbd_key(g_prov.form_kbd, &kbd_key_specs[i], i);
  }
  prov_set_kbd_map(false);

  // 屏幕右上角 Wi-Fi 图标也能打开面板
  if (objects.image_weather_1) {
    lv_obj_add_flag(objects.image_weather_1, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(objects.image_weather_1, app_ui_wifi_icon_cb,
                        LV_EVENT_CLICKED, NULL);
  }

  // 旧的内置 keyboard 已废弃, 隐藏掉
  if (objects.obj0) {
    lv_obj_add_flag(objects.obj0, LV_OBJ_FLAG_HIDDEN);
  }

  // 全树套 hs20, 但跳过 keyboard / button matrix 保留默认字体显示 LVGL 图标
  provision_apply_font_tree(panel, app_assets_font_ui_25());

  // 默认隐藏面板, 由用户点 Wi-Fi 图标打开 (或启动时若 NVS 没配置则展示)
  memset(&g_prov.saved_config, 0, sizeof(g_prov.saved_config));
  g_prov.has_saved_config =
      (wifi_config_store_load(&g_prov.saved_config) == ESP_OK) &&
      g_prov.saved_config.valid;
  provision_page_set_visible(!g_prov.has_saved_config);
  if (g_prov.has_saved_config) {
    ESP_LOGI(TAG, "✅ NVS 已有 SSID=%s, 启动不展示配网面板",
             g_prov.saved_config.ssid);
  } else {
    ESP_LOGW(TAG, "⚠️ NVS 没有配网信息, 启动展示配网面板");
  }
}
esp_err_t provision_page_start_wifi(void) {
  esp_err_t err = wifi_scanner_init(prov_on_wifi_event, NULL);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "❌ wifi_scanner_init 失败: %s", esp_err_to_name(err));
    prov_set_status("Wi-Fi 初始化失败, 请检查 C6 链路", lv_color_hex(0xFF9B9B));
    return err;
  }
  home_weather_time_service_start_once();
  if (g_prov.has_saved_config) {
    ESP_LOGI(TAG, "📡 使用已保存配网信息自动连接: %s", g_prov.saved_config.ssid);
    g_prov.is_connecting = true;
    g_prov.connecting_saved_config = true;
    g_prov.saved_connect_retries = 0;
    esp_err_t connect_err = wifi_scanner_connect(g_prov.saved_config.ssid, g_prov.saved_config.password);
    if (connect_err != ESP_OK) {
      ESP_LOGE(TAG, "❌ 自动连接已保存 Wi-Fi 失败: %s", esp_err_to_name(connect_err));
      g_prov.is_connecting = false;
      g_prov.connecting_saved_config = false;
      g_prov.saved_connect_retries = 0;
      app_task_manager_request_switch(APP_PAGE_PROVISION);
      prov_set_status("自动连接失败, 请重新配网", lv_color_hex(0xFF9B9B));
    }
  } else {
    app_task_manager_request_switch(APP_PAGE_PROVISION);
  }
  g_prov.initialized = true;
  return ESP_OK;
}
