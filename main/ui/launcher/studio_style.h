#pragma once

#include "lvgl.h"

// 暖木桌面的纸面、胡桃木、黄铜与仪表玻璃色。
enum {
    STUDIO_PAPER = 0xFFF1D9, STUDIO_LINEN = 0xEFDBC0,
    STUDIO_INK = 0x402B1D, STUDIO_MUTED = 0x705441,
    STUDIO_WALNUT = 0x65432F, STUDIO_BRASS = 0x946035,
    STUDIO_RIM = 0xCDA779, STUDIO_GLASS = 0x29231D
};

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    STUDIO_KEY_MAPLE, STUDIO_KEY_CLAY, STUDIO_KEY_HONEY, STUDIO_KEY_SAGE, STUDIO_KEY_WALNUT
} studio_key_t;

void studio_add_wood_key(lv_obj_t *obj, studio_key_t material);
void studio_add_ivory_panel(lv_obj_t *obj);

void studio_add_backdrop(lv_obj_t *parent);
const lv_image_dsc_t *studio_robot_portrait(void);
void studio_add_game_shelf(lv_obj_t *parent);

#ifdef __cplusplus
}
#endif
