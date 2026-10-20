// -*- coding: utf-8 -*-
// 🛡️ 防撕裂显示：LVGL 整屏 DIRECT 渲染 + PPA 按脏区旋转写后台帧缓冲 + DPI 双帧缓冲场同步切换。
// 与面板无关，所有屏共用；面板侧只需 DPI num_fbs = 2，并交出真正的 DPI 面板句柄。
#pragma once

#include <stdint.h>

#include "esp_lcd_types.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 创建防撕裂 LVGL 显示（整个工程只创建一次）
 *
 * @param dpi_panel 真正的 DPI 面板句柄（esp_lcd_new_panel_dpi 返回的对象），num_fbs 至少为 2
 * @param h_res     面板物理水平分辨率（LVGL 绘制宽度）
 * @param v_res     面板物理垂直分辨率
 * @param fb_h_res  DPI 帧缓冲每行像素数（0 = 与 h_res 相同）
 * @param fb_x_offset 画面写入帧缓冲的起始列（窄屏源极偏移用，其余列保持黑色）
 * @param cf        LV_COLOR_FORMAT_RGB565 或 LV_COLOR_FORMAT_RGB888，须与 DPI 输入格式一致
 * @return 成功返回 LVGL 显示对象，失败返回 NULL
 *
 * @note 内部调用 LVGL API，必须在 lvgl_port 锁内调用。旋转用 lv_display_set_rotation，
 *       任意角度均由 PPA 完成（按脏区，旋转变化后整帧），触摸坐标由 LVGL 按显示旋转自动换算。
 *       创建时切换到 fb0，并等待旧缓冲退出扫描；允许在视频播放失败后接管 DPI。
 */
lv_display_t *lcd_display_create(esp_lcd_panel_handle_t dpi_panel, uint32_t h_res,
                                 uint32_t v_res, uint32_t fb_h_res, uint32_t fb_x_offset,
                                 lv_color_format_t cf);

#ifdef __cplusplus
}
#endif
