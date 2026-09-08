// -*- coding: utf-8 -*-
#include "app_screen.h"

#include "esp_log.h"
#include "lvgl.h"

#include "lv_2048_game.h"
#include "lv_breakout.h"
#include "lv_dino_run.h"
#include "lv_main_menu.h"

static const char *TAG = "app_screen";

static app_screen_t s_current_screen = APP_SCREEN_MENU;

app_screen_t app_screen_current(void) {
  return s_current_screen;
}

static const char *screen_name(app_screen_t screen) {
  switch (screen) {
    case APP_SCREEN_MENU:
      return "menu";
    case APP_SCREEN_2048:
      return "2048";
    case APP_SCREEN_DINO:
      return "dino";
    case APP_SCREEN_BREAKOUT:
      return "breakout";
    default:
      return "unknown";
  }
}

static void destroy_game_only(app_screen_t screen) {
  switch (screen) {
    case APP_SCREEN_2048:
      ui_2048_game_destroy();
      break;
    case APP_SCREEN_DINO:
      ui_dino_run_destroy();
      break;
    case APP_SCREEN_BREAKOUT:
      ui_breakout_destroy();
      break;
    default:
      break;
  }
}

esp_err_t app_screen_launch_game(app_screen_t screen, lv_obj_t *parent) {
  if (screen != APP_SCREEN_2048 && screen != APP_SCREEN_DINO &&
      screen != APP_SCREEN_BREAKOUT) {
    ESP_LOGW(TAG, "⚠️ 无效游戏入口: %d", (int)screen);
    return ESP_ERR_INVALID_ARG;
  }

  lv_obj_t *target_parent = parent ? parent : lv_layer_top();
  if (s_current_screen == APP_SCREEN_MENU) {
    ui_main_menu_destroy();
  } else {
    destroy_game_only(s_current_screen);
  }

  switch (screen) {
    case APP_SCREEN_2048:
      ui_2048_game_create(target_parent);
      break;
    case APP_SCREEN_DINO:
      ui_dino_run_create(target_parent);
      break;
    case APP_SCREEN_BREAKOUT:
      ui_breakout_create(target_parent);
      break;
    default:
      return ESP_ERR_INVALID_ARG;
  }

  s_current_screen = screen;
  ESP_LOGI(TAG, "🎮 游戏子页面进入: %s", screen_name(screen));
  return ESP_OK;
}

void app_back_to_menu(void) {
  if (s_current_screen == APP_SCREEN_MENU) {
    return;
  }

  destroy_game_only(s_current_screen);
  ui_main_menu_create(lv_layer_top());
  s_current_screen = APP_SCREEN_MENU;
  ESP_LOGI(TAG, "🏠 返回游戏大厅");
}

void app_destroy_current_screen(void) {
  if (s_current_screen == APP_SCREEN_MENU) {
    ui_main_menu_destroy();
  } else {
    destroy_game_only(s_current_screen);
  }
  s_current_screen = APP_SCREEN_MENU;
  ESP_LOGI(TAG, "🧹 游戏页面已销毁");
}

void app_reset_current_game(void) {
  switch (s_current_screen) {
    case APP_SCREEN_2048:
      ui_2048_game_reset();
      break;
    case APP_SCREEN_DINO:
      ui_dino_run_reset();
      break;
    case APP_SCREEN_BREAKOUT:
      ui_breakout_reset();
      break;
    default:
      break;
  }
}
