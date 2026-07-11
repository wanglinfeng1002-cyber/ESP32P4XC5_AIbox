// -*- coding: utf-8 -*-
// 🖥️ 屏幕二选一开关：把 LCD_PANEL_ACTIVE 指向下面任一屏描述，重新编译即可。
//   两块屏共用同一 MIPI-DSI 接口（RST=26/BL=30/TP=28·29·27，见 main.c）：
//     - lcd_panel_st7703    4   寸 720x720  RGB565 触摸 GT911
//     - lcd_panel_axs15260  6.2 寸 452x1280 RGB888 触摸 AXS15260(内置)
//
//   新增屏：在 lcd_panel.h 加 extern，在对应 .c 填 lcd_panel_desc_t，再改这里。
#pragma once

#include "lcd_panel.h"

// ====== 在这里选择当前使用的屏幕 ======
// #define LCD_PANEL_ACTIVE   lcd_panel_axs15260
#define LCD_PANEL_ACTIVE   lcd_panel_st7703
