/**
 * @file lv_main_menu.h
 * @brief 游戏主菜单 (横屏 1280x452, 4 张游戏卡片)
 */
#ifndef LV_MAIN_MENU_H
#define LV_MAIN_MENU_H

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

void ui_main_menu_create(lv_obj_t * parent);
void ui_main_menu_hide(void);
void ui_main_menu_destroy(void);
void ui_main_menu_set_home_cb(void (*cb)(void *user_ctx), void *user_ctx);

#ifdef __cplusplus
}
#endif

#endif
