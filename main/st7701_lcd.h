// -*- coding: utf-8 -*-
// ST7701 480x480 MIPI-DSI 圆屏驱动（2.76 寸）。
#pragma once

#include "esp_err.h"
#include "esp_lcd_types.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ST7701_LCD_H_RES 480
#define ST7701_LCD_V_RES 480

// 初始化 MIPI DSI 总线 + ST7701 面板 + 背光。out_io 可传 NULL。
esp_err_t st7701_lcd_init(esp_lcd_panel_handle_t *out_panel, esp_lcd_panel_io_handle_t *out_io);

// 背光开关（true=亮）。
void st7701_lcd_set_backlight(bool on);

#ifdef __cplusplus
}
#endif
