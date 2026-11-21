/**
 * @file lv_2048_game.h
 * @brief LVGL 2048 横屏小游戏
 */

#ifndef LV_2048_GAME_H
#define LV_2048_GAME_H

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 创建 2048 游戏界面
 */
void ui_2048_game_create(lv_obj_t * parent);

/**
 * @brief 销毁 2048 游戏资源
 */
void ui_2048_game_destroy(void);

/**
 * @brief 重开一局
 */
void ui_2048_game_reset(void);

#ifdef __cplusplus
}
#endif

#endif // LV_2048_GAME_H
