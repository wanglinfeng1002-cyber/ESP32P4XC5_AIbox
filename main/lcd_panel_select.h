// -*- coding: utf-8 -*-
// 🖥️ 屏幕多选一开关：把 LCD_PANEL_ACTIVE 指向下面任一屏描述，重新编译即可。
//   各屏共用同一 MIPI-DSI 接口（RST=26/BL=30/TP=28·29·27，见 main.c）：
//     - lcd_panel_st7703_4in     4    寸 720x720  RGB565 触摸 GT911
//     - lcd_panel_axs15260_6_2in 6.2  寸 452x1280 RGB888 触摸 AXS15260(内置)
//     - lcd_panel_st7701_2_76in  2.76 寸 480x480  RGB565 触摸 CST826
//     - lcd_panel_st7701_2_1in   2.1  寸 480x480  RGB565 无触摸（球形显示）
//     - lcd_panel_gx610_12in     12 寸 140x1920 RGB565 内置触摸（条形，横屏旋转 90°）
//     - lcd_panel_jd9366_10_1in  10.1 寸 800x1280 RGB565 JD9366T 触摸
//     - lcd_panel_jd9365_10_1in  10.1 寸 800x1280 RGB565 无触摸
//     - lcd_panel_fl7703_4in     4    寸 720x720  RGB565 触摸 FT6336U(定制地址 0x48)
//
//   新增屏：在 lcd_panel.h 加 extern，在对应 .c 填 lcd_panel_desc_t，再改这里。
#pragma once

#include "lcd_panel.h"

// ====== 在这里选择当前使用的屏幕 ======
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9366_10_1in
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9365_10_1in
// #define LCD_PANEL_ACTIVE   lcd_panel_fl7703_4in
#define LCD_PANEL_ACTIVE   lcd_panel_gx610_12in
// #define LCD_PANEL_ACTIVE   lcd_panel_st7701_2_1in
// #define LCD_PANEL_ACTIVE   lcd_panel_st7701_2_76in
// #define LCD_PANEL_ACTIVE   lcd_panel_axs15260_6_2in
// #define LCD_PANEL_ACTIVE   lcd_panel_st7703_4in
