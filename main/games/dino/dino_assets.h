/**
 * @file dino_assets.h
 * @brief dinosaur.game 离线精灵图裁剪出的 LVGL 贴图声明
 */
#ifndef DINO_ASSETS_H
#define DINO_ASSETS_H

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const lv_image_dsc_t dino_trex_still;  /* T-Rex 起跳/站立帧: 56x60 */
extern const lv_image_dsc_t dino_trex_run1;  /* T-Rex 跑步帧 1: 56x60 */
extern const lv_image_dsc_t dino_trex_run2;  /* T-Rex 跑步帧 2: 56x60 */
extern const lv_image_dsc_t dino_cactus_small;  /* 小仙人掌: 22x45 */
extern const lv_image_dsc_t dino_cactus_tall;  /* 大仙人掌: 32x64 */
extern const lv_image_dsc_t dino_cactus_double;  /* 双仙人掌: 64x64 */
extern const lv_image_dsc_t dino_ptera_1;  /* 翼龙帧 1: 59x51 */
extern const lv_image_dsc_t dino_ptera_2;  /* 翼龙帧 2: 59x51 */
extern const lv_image_dsc_t dino_cloud;  /* 云朵: 59x18 */
extern const lv_image_dsc_t dino_ground;  /* 地面碎线: 768x15 */

#ifdef __cplusplus
}
#endif

#endif
