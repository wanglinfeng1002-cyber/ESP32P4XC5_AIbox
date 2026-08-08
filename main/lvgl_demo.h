// -*- coding: utf-8 -*-
// LVGL 接入 MIPI 屏（型号见 lcd_panel_select.c） + GT911 触摸，并作为摄像头预览画布。
#pragma once

#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_lcd_types.h"

#ifdef __cplusplus
extern "C" {
#endif

// 用已初始化好的面板/命令口启动 LVGL。GT911 与 AXP2101 共用 I2C1，
// 摄像头 SCCB 仍由 esp_video 使用 I2C0/IO7/IO8 初始化。
esp_err_t lvgl_demo_start(esp_lcd_panel_handle_t panel,
                          esp_lcd_panel_io_handle_t io,
                          i2c_master_bus_handle_t touch_i2c_bus);

#ifdef __cplusplus
}
#endif
