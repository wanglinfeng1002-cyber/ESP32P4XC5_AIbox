// -*- coding: utf-8 -*-
#pragma once

#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  APP_SCREEN_MENU = 0,
  APP_SCREEN_2048,
  APP_SCREEN_DINO,
  APP_SCREEN_BREAKOUT,
} app_screen_t;

app_screen_t app_screen_current(void);
esp_err_t app_screen_launch_game(app_screen_t screen, lv_obj_t *parent);

/** 🏠 销毁当前游戏并重建游戏大厅，游戏大厅状态下无操作 */
void app_back_to_menu(void);

/** 🧹 销毁当前游戏或游戏大厅，不重建菜单 */
void app_destroy_current_screen(void);

/** 🔄 重开当前游戏，游戏大厅状态下无操作 */
void app_reset_current_game(void);

#ifdef __cplusplus
}
#endif
