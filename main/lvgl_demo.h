// -*- coding: utf-8 -*-
// LVGL 接入 ST7703 MIPI 屏 + GT911 触摸，并显示 lv_demo_widgets。
#pragma once

#include "esp_err.h"
#include "esp_lcd_types.h"

#ifdef __cplusplus
extern "C" {
#endif

// 用已初始化好的面板/命令口启动 LVGL（含 GT911 触摸，触摸失败不影响显示），
// 并加载 lv_demo_widgets。LVGL 自身的刷新由 esp_lvgl_port 后台任务负责。
esp_err_t lvgl_demo_start(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t io);

#ifdef __cplusplus
}
#endif
