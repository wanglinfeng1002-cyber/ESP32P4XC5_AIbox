// -*- coding: utf-8 -*-
// 🖥️ 屏幕多选一开关：把 LCD_PANEL_ACTIVE 指向下面任一屏描述，重新编译即可。
//   各屏共用同一 MIPI-DSI 接口（RST=26/BL=30/TP=28·29·27，见 main.c）：
//     - lcd_panel_st7703_4in     4    寸 720x720  RGB565 触摸 GT911
//     - lcd_panel_axs15260_6_2in 6.2  寸 452x1280 RGB888 触摸 AXS15260(内置)
//     - lcd_panel_st7701_2_76in  2.76 寸 480x480  RGB565 触摸 CST826
//     - lcd_panel_st7701_2_1in   2.1  寸 480x480  RGB565 无触摸（球形显示）
//     - lcd_panel_gx610_12in     12 寸 140x1920 RGB565 内置触摸（条形，横屏旋转 90°）
//     - lcd_panel_gx610_12in_notouch 12 寸 140x1920 RGB565 无触摸（同上，模组不带触摸，加载条形屏展示界面）
//     - lcd_panel_jd9366_10_1in  10.1 寸 800x1280 RGB565 JD9366T 触摸
//     - lcd_panel_jd9365_10_1in  10.1 寸 800x1280 RGB565 无触摸
//     - lcd_panel_fl7703_4in     4    寸 720x720  RGB565 触摸 FT6336U(定制地址 0x48)
//     - lcd_panel_st7703_4in_round 4  寸圆屏 720x720 RGB565 无触摸（8685 模组，厂家专用初始化序列）
//     - lcd_panel_jd9365_5in     5    寸 720x1280 RGB565 无触摸（8862A 模组，厂家专用初始化序列）
//     - lcd_panel_jd9365tx_5_08in 5.08 寸 720x720 RGB565 Jadard In-Cell 触摸（IVO G050PH + JD9365TX）
//     - lcd_panel_fl7707n_9_2in  9.2  寸 462x1920 RGB565 无触摸（AV092K5U-N10 + FL7707N，反扫）
//     - lcd_panel_jd9365da_3_4in 3.4  寸 800x800  RGB565 触摸 GT911（BOE QV034LDQ-N80 + JD9365DA-H3）
//     - lcd_panel_jd9365da_4in   4    寸 720x720  RGB565 触摸 GT911（BOE QV040LDQ-N80 + JD9365DA-H3）
//     - lcd_panel_jd9365tn_9_3in 9.3  寸 600x1600 RGB565 In-Cell 触摸 0x68（天马 TM093XYKS01-00 / 高信 GX093-I4018E30A-05 + JD9365TN，长条）
//     - lcd_panel_jd9366tc_10_25in 10.25 寸 720x1920 RGB888 In-Cell 触摸 0x68（INX A325 + JD9366TC，长条）
//     - lcd_panel_jd9366tc_12_3in 12.3 寸 720x1920 RGB888 In-Cell 触摸 0x68（高信 GX123-40MB-A1 + JD9366TC，长条）
//     - lcd_panel_fl51277_10_2in 10.2 寸 440x1920 RGB888 TDDI 触摸 Sitronix 0x55（高信 GX1011S20217 + FL51277，长条）
//     - lcd_panel_st7701s_4_58in 4.58 寸 320x960 RGB565 无触摸（海量视界 HL046AQV8844ANT + ST7701S，长条）
//     - lcd_panel_fl7707_6_9in   6.9  寸 280x1424 RGB565 无触摸（海量视界 HL070BFW8639ANT + FL7707-G5，长条）
//     - lcd_panel_gc9503_6_36in  6.36 寸 360x960 RGB565 无触摸（JBS636VAN01-P2 + GC9503，长条）
//
//   新增屏：在 lcd_panel.h 加 extern，在对应 .c 填 lcd_panel_desc_t，再改这里。
#pragma once

#include "lcd_panel.h"

// ====== 在这里选择当前使用的屏幕 ======
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9366_10_1in
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9365_10_1in
// #define LCD_PANEL_ACTIVE   lcd_panel_fl7703_4in
// #define LCD_PANEL_ACTIVE   lcd_panel_gx610_12in
// #define LCD_PANEL_ACTIVE   lcd_panel_gx610_12in_notouch
// #define LCD_PANEL_ACTIVE   lcd_panel_st7701_2_1in
// #define LCD_PANEL_ACTIVE   lcd_panel_st7701_2_76in
// #define LCD_PANEL_ACTIVE   lcd_panel_axs15260_6_2in
// #define LCD_PANEL_ACTIVE   lcd_panel_st7703_4in
// #define LCD_PANEL_ACTIVE   lcd_panel_st7703_4in_round
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9365_5in
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9365tx_5_08in
// #define LCD_PANEL_ACTIVE   lcd_panel_fl7707n_9_2in
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9365da_3_4in
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9365da_4in
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9365tn_9_3in
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9366tc_10_25in
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9366tc_12_3in
// #define LCD_PANEL_ACTIVE   lcd_panel_fl51277_10_2in
#define LCD_PANEL_ACTIVE   lcd_panel_fl7707_6_9in
// #define LCD_PANEL_ACTIVE   lcd_panel_st7701s_4_58in
// #define LCD_PANEL_ACTIVE   lcd_panel_gc9503_6_36in

// ====== 🎹 面板身份自动判定（勿手改）======
// 钢琴 demo 是为 12 寸条形屏(1920x140)设计的，仅在选中 gx610 时启用；
// 其余面板默认加载 lv_demo_widgets。原理：token 拼接命中下面的 =1 宏，
// 未命中的面板拼出未定义标识符，#if 中按 0 处理。
#define _LCD_PANEL_TOKEN_lcd_panel_gx610_12in 1
#define _LCD_PANEL_IS_GX610_2(t) _LCD_PANEL_TOKEN_##t
#define _LCD_PANEL_IS_GX610_1(t) _LCD_PANEL_IS_GX610_2(t)
#define LCD_PANEL_ACTIVE_IS_GX610 _LCD_PANEL_IS_GX610_1(LCD_PANEL_ACTIVE)

// 无触摸 GX610 不能弹钢琴，改加载条形屏展示界面（ui_strip.c）；判定原理同上。
#define _LCD_PANEL_STRIP_TOKEN_lcd_panel_gx610_12in_notouch 1
#define _LCD_PANEL_IS_STRIP_2(t) _LCD_PANEL_STRIP_TOKEN_##t
#define _LCD_PANEL_IS_STRIP_1(t) _LCD_PANEL_IS_STRIP_2(t)
#define LCD_PANEL_ACTIVE_IS_STRIP _LCD_PANEL_IS_STRIP_1(LCD_PANEL_ACTIVE)
