// -*- coding: utf-8 -*-
// ST7703 720x720 MIPI-DSI 屏幕驱动（从 esp32p4_4in_st7703_mipi 移植，引脚改为本板 AIbox 定义）
#pragma once

#include "esp_err.h"
#include "esp_lcd_types.h"

#ifdef __cplusplus
extern "C" {
#endif

// 面板分辨率
#define ST7703_LCD_H_RES 720
#define ST7703_LCD_V_RES 720

// 初始化 MIPI DSI 总线 + ST7703 面板 + 背光。
// 成功时通过 out_panel 返回面板句柄，out_io 返回 DBI 命令接口句柄（LVGL 需要）。
// out_io 可传 NULL（不需要时）。
esp_err_t st7703_lcd_init(esp_lcd_panel_handle_t *out_panel, esp_lcd_panel_io_handle_t *out_io);

// 背光开关（true=亮）。
void st7703_lcd_set_backlight(bool on);

#ifdef __cplusplus
}
#endif
