// -*- coding: utf-8 -*-
#pragma once

#include <stdint.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

lv_obj_t *app_nav_button_create_home(lv_obj_t *parent, lv_align_t align,
                                     int32_t x_ofs, int32_t y_ofs,
                                     lv_event_cb_t cb, void *user_data);

#ifdef __cplusplus
}
#endif
