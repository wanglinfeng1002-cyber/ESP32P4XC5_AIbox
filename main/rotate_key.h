// -*- coding: utf-8 -*-
// BOOT 按键切换横屏/竖屏：与具体面板无关，任何屏都能用。
#pragma once

#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 启动 BOOT 键横竖屏切换
 *
 * 按一次在横屏与竖屏之间切换。以面板的物理长宽判定哪个旋转角是竖屏：
 * 物理竖屏（h_res <= v_res）时 0° 为竖屏、90° 为横屏，物理横屏时反过来。
 * 初始方向沿用面板描述里的 init_rotation，不做改动。
 *
 * @param disp   已创建的 LVGL 显示
 * @param h_res  面板物理水平分辨率
 * @param v_res  面板物理垂直分辨率
 * @return ESP_OK 成功；失败时不影响显示，只是没有按键切换
 */
esp_err_t rotate_key_start(lv_display_t *disp, uint32_t h_res, uint32_t v_res);

#ifdef __cplusplus
}
#endif
