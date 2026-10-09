// -*- coding: utf-8 -*-
// 无触摸条形屏展示界面（为 GX610 12 寸 1920x140 横屏设计）。
// 只依赖 LVGL，不需要任何输入设备：所有内容由 lv_timer 自动驱动。
// 横竖屏切换（BOOT 键）时自动在横排 / 竖排两种版面间重排。
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

// 在 parent（传 NULL 则用当前活动屏）上铺满展示界面。
// 必须在 lvgl_port 锁内调用，且只调用一次。
void ui_strip_create(lv_obj_t *parent);

#ifdef __cplusplus
}
#endif
