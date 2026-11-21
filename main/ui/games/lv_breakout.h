/**
 * @file lv_breakout.h
 * @brief 打砖块小游戏 (横屏 1280x452)
 *
 * 玩法: 触摸滑动控制底部球拍, 球反弹击碎上方砖块, 接住道具并逐关推进.
 */
#ifndef LV_BREAKOUT_H
#define LV_BREAKOUT_H

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

void ui_breakout_create(lv_obj_t * parent);
void ui_breakout_destroy(void);
void ui_breakout_reset(void);

#ifdef __cplusplus
}
#endif

#endif
