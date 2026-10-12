// -*- coding: utf-8 -*-
// ST7701S 320x960 MIPI-DSI 长条屏（4.58 寸，海量视界 HL046AQV8844ANT / AUO H458VAT01，无触摸）。
// 对外只导出 lcd_panel_st7701s_4_58in（见 lcd_panel.h）；本头仅提供分辨率宏。
#pragma once

#define ST7701S_4_58IN_H_RES 320
#define ST7701S_4_58IN_V_RES 960

// ST7701S 源极按 480 列排布，本面板 320 列接在中间（实测：只发 320 列时一侧被裁 80 列、
// 另一侧 80 列为噪点）。DPI 每行发 480 像素，画面放在第 80～399 列。
#define ST7701S_4_58IN_DPI_H_RES    480
#define ST7701S_4_58IN_DPI_X_OFFSET 80
