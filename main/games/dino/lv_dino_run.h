/**
 * @file lv_dino_run.h
 * @brief 小恐龙跑酷 (横屏 1280x452)
 *
 * 玩法: 按下屏幕跳跃, 躲避从右侧滚动而来的仙人掌. 撞到则游戏结束.
 */
#ifndef LV_DINO_RUN_H
#define LV_DINO_RUN_H

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

void ui_dino_run_create(lv_obj_t * parent);
void ui_dino_run_destroy(void);
void ui_dino_run_reset(void);

#ifdef __cplusplus
}
#endif

#endif
