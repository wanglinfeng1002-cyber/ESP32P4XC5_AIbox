/**
 * @file breakout_assets.h
 * @brief blockbreaker.co 游戏精灵图裁剪出的 LVGL 贴图声明
 */
#ifndef BREAKOUT_ASSETS_H
#define BREAKOUT_ASSETS_H

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const lv_image_dsc_t breakout_brick_blue;  /* 蓝色普通砖块: 60x32 */
extern const lv_image_dsc_t breakout_brick_red;  /* 红色普通砖块: 60x32 */
extern const lv_image_dsc_t breakout_brick_yellow;  /* 黄色普通砖块: 60x32 */
extern const lv_image_dsc_t breakout_brick_green;  /* 绿色普通砖块: 60x32 */
extern const lv_image_dsc_t breakout_brick_life;  /* 生命图标砖块: 60x32 */
extern const lv_image_dsc_t breakout_brick_multi;  /* 多球图标砖块: 60x32 */
extern const lv_image_dsc_t breakout_brick_wide;  /* 加宽图标砖块: 60x32 */
extern const lv_image_dsc_t breakout_brick_shrink;  /* 缩短图标砖块: 60x32 */
extern const lv_image_dsc_t breakout_brick_slow;  /* 慢速图标砖块: 60x32 */
extern const lv_image_dsc_t breakout_brick_wall_blue;  /* 蓝色耐久砖块: 60x32 */
extern const lv_image_dsc_t breakout_brick_wall_red;  /* 红色耐久砖块: 60x32 */
extern const lv_image_dsc_t breakout_brick_speed;  /* 加速条纹砖块: 60x32 */
extern const lv_image_dsc_t breakout_brick_tnt;  /* 爆炸砖块: 60x32 */
extern const lv_image_dsc_t breakout_ball_white;  /* 白色小球: 24x24 */
extern const lv_image_dsc_t breakout_power_multi;  /* 多球道具: 24x24 */
extern const lv_image_dsc_t breakout_power_wide;  /* 加宽道具: 24x24 */
extern const lv_image_dsc_t breakout_power_shrink;  /* 缩短道具: 24x24 */
extern const lv_image_dsc_t breakout_power_slow;  /* 慢速道具: 24x24 */
extern const lv_image_dsc_t breakout_power_life;  /* 生命道具: 24x24 */
extern const lv_image_dsc_t breakout_icon_sound_on;  /* 音效开启图标: 20x20 */
extern const lv_image_dsc_t breakout_icon_sound_off;  /* 音效关闭图标: 20x20 */
extern const lv_image_dsc_t breakout_icon_fullscreen_off;  /* 全屏状态图标: 20x20 */

#ifdef __cplusplus
}
#endif

#endif
