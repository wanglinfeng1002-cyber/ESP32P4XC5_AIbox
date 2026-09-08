// -*- coding: utf-8 -*-
/**
 * @file lv_main_menu.c
 * @brief 🎮 游戏大厅实现，具体游戏创建统一交给 app_screen 路由
 */

#include "lv_main_menu.h"

#include <stdint.h>

#include "app_assets.h"
#include "app_nav_button.h"
#include "app_screen.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "menu";

static lv_obj_t *s_root = NULL;
static void (*s_home_cb)(void *user_ctx) = NULL;
static void *s_home_user_ctx = NULL;

#define CARD_W 330
#define CARD_H 360
#define CARD_GAP 70
#define CARD_START_X 75
#define CARD_Y_OFFSET 34
#define CARD_ICON_SCALE 312

static void label_fit_box(lv_obj_t *label, int32_t width,
                          lv_text_align_t align) {
  lv_obj_set_width(label, width);
  lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_align(label, align, 0);
}

static void launch_game_cb(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;

  app_screen_t screen = (app_screen_t)(uintptr_t)lv_event_get_user_data(e);
  lv_obj_t *parent = s_root ? lv_obj_get_parent(s_root) : lv_layer_top();
  ESP_ERROR_CHECK(app_screen_launch_game(screen, parent ? parent : lv_layer_top()));
}

static void home_cb(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (s_home_cb) {
    s_home_cb(s_home_user_ctx);
  }
}

static void menu_gesture_cb(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_GESTURE) return;
  lv_indev_t *indev = lv_indev_active();
  if (!indev) return;
  lv_dir_t dir = lv_indev_get_gesture_dir(indev);
  if (dir == LV_DIR_TOP || dir == LV_DIR_BOTTOM) {
    ESP_LOGI(TAG, "🖱️ 游戏大厅%s滑返回主页",
             dir == LV_DIR_TOP ? "上" : "下");
    if (s_home_cb) {
      s_home_cb(s_home_user_ctx);
    }
    lv_indev_wait_release(indev);
  }
}

/* 🎮 透明点击区：只显示实际图片与标题，避免旧卡片背景干扰透明图标 */
static void create_card(lv_obj_t *parent, int x_offset, const char *title,
                        app_image_id_t icon_id, app_screen_t screen) {
  lv_obj_t *btn = lv_button_create(parent);
  lv_obj_set_size(btn, CARD_W, CARD_H);
  lv_obj_align(btn, LV_ALIGN_LEFT_MID, x_offset, CARD_Y_OFFSET);
  lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
  lv_obj_set_style_bg_opa(btn, LV_OPA_20, LV_STATE_PRESSED);
  lv_obj_set_style_bg_color(btn, lv_color_hex(0xFFFFFF), LV_STATE_PRESSED);
  lv_obj_set_style_border_width(btn, 0, 0);
  lv_obj_set_style_shadow_width(btn, 0, 0);
  lv_obj_set_style_pad_all(btn, 0, 0);
  lv_obj_add_event_cb(btn, launch_game_cb, LV_EVENT_CLICKED,
                      (void *)(uintptr_t)screen);

  lv_obj_t *icon = lv_image_create(btn);
  lv_image_set_src(icon, app_assets_get_image(icon_id));
  lv_image_set_scale(icon, CARD_ICON_SCALE);
  lv_image_set_antialias(icon, false);
  lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 8);

  lv_obj_t *title_label = lv_label_create(btn);
  lv_label_set_text(title_label, title);
  lv_obj_set_style_text_color(title_label, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(title_label, app_assets_font_title_40(), 0);
  label_fit_box(title_label, CARD_W - 24, LV_TEXT_ALIGN_CENTER);
  lv_obj_align(title_label, LV_ALIGN_BOTTOM_MID, 0, -10);
}

void ui_main_menu_create(lv_obj_t *parent) {
  if (s_root) {
    ui_main_menu_destroy();
  }

  int64_t start_us = esp_timer_get_time();
  s_root = lv_obj_create(parent);
  lv_obj_set_size(s_root, LV_PCT(100), LV_PCT(100));
  lv_obj_set_style_bg_color(s_root, lv_color_hex(0x10151D), 0);
  lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(s_root, 0, 0);
  lv_obj_set_style_pad_all(s_root, 0, 0);
  lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(s_root, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(s_root, menu_gesture_cb, LV_EVENT_GESTURE, NULL);

  lv_obj_t *title = lv_label_create(s_root);
  lv_label_set_text(title, "游戏大厅");
  lv_obj_set_style_text_color(title, lv_color_hex(0xF7F1E8), 0);
  lv_obj_set_style_text_font(title, app_assets_font_title_40(), 0);
  label_fit_box(title, 360, LV_TEXT_ALIGN_CENTER);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 18);

  app_nav_button_create_home(s_root, LV_ALIGN_TOP_RIGHT, -16, 14, home_cb,
                             NULL);

  int x = CARD_START_X;
  create_card(s_root, x, "2048", APP_IMAGE_GAME_2048, APP_SCREEN_2048);
  x += CARD_W + CARD_GAP;
  create_card(s_root, x, "小恐龙", APP_IMAGE_GAME_DINO, APP_SCREEN_DINO);
  x += CARD_W + CARD_GAP;
  create_card(s_root, x, "打砖块", APP_IMAGE_GAME_BREAKOUT,
              APP_SCREEN_BREAKOUT);

  ESP_LOGI(TAG, "🎮 游戏大厅已创建 (3 cards, %lldms)",
           (long long)((esp_timer_get_time() - start_us) / 1000));
}

void ui_main_menu_hide(void) {
  if (s_root) {
    ui_main_menu_destroy();
    ESP_LOGI(TAG, "🧹 游戏大厅已销毁");
  }
}

void ui_main_menu_destroy(void) {
  if (s_root) {
    lv_obj_delete(s_root);
    s_root = NULL;
  }
}

void ui_main_menu_set_home_cb(void (*cb)(void *user_ctx), void *user_ctx) {
  s_home_cb = cb;
  s_home_user_ctx = user_ctx;
}
