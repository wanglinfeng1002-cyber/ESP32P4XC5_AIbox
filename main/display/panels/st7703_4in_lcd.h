// -*- coding: utf-8 -*-
// ST7703 720x720 MIPI-DSI 屏（4 寸）。对外只导出 lcd_panel_st7703_4in（见 lcd_panel.h），
// 本头仅提供分辨率宏。初始化/触摸实现全部封在 st7703_4in_lcd.c 内部（static）。
#pragma once

// 面板分辨率
#define ST7703_LCD_H_RES 720
#define ST7703_LCD_V_RES 720
