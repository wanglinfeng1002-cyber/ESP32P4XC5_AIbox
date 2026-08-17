// -*- coding: utf-8 -*-
// JD9365TX 5.08 寸 720x720 MIPI-DSI 屏幕驱动（IVO G050PH 模组）。
// 接口与 axs15260_lcd.h 一致，两块屏由 panel_select.h 二选一。
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "esp_lcd_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define JD9365TX_LCD_H_RES  720
#define JD9365TX_LCD_V_RES  720

// 色深：3=RGB888 / 2=RGB565。只改这一个值即可——驱动内的 DPI 色彩格式与
// DSI lane 速率都由它推导，panel_select.h 也从这里取值，不会各改各的。
#define JD9365TX_LCD_COLOR_BYTES  3

// 初始化 MIPI DSI 总线、JD9365TX 面板和背光。
// 返回底层 DPI 面板句柄，供 USB 副屏和摄像头直刷路径使用。
esp_err_t jd9365tx_lcd_init(esp_lcd_panel_handle_t *out_panel,
                            esp_lcd_panel_io_handle_t *out_io);

// 背光开关（true=亮）。
void jd9365tx_lcd_set_backlight(bool on);

#ifdef __cplusplus
}
#endif
