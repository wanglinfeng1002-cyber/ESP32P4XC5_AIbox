// -*- coding: utf-8 -*-
// 🖥️ 屏幕多选一开关：把 LCD_PANEL_ACTIVE 指向下面任一屏描述，重新编译即可。
//   各屏共用同一 MIPI-DSI 接口（RST=26/BL=30/TP=28·29·27，见 main.c）：
//     - lcd_panel_st7703_4in     4    寸 720x720  RGB565 触摸 GT911
//     - lcd_panel_axs15260_6_2in 6.2  寸 452x1280 RGB888 触摸 CST826（兼容 AXS15260 内置触摸）
//     - lcd_panel_st7701s_2_8in  2.8  寸 480x480  RGB888 海量视界 HL028BWV8541DCT4，CST836U
//     - lcd_panel_st7701_2_76in  2.76 寸 480x480  RGB565 触摸 CST826
//     - lcd_panel_st7701_2_1in   2.1  寸 480x480  RGB565 无触摸（球形显示）
//     - lcd_panel_gx610_12in     12 寸 140x1920 RGB565 内置触摸（条形，横屏旋转 90°）
//     - lcd_panel_gx610_12in_notouch 12 寸 140x1920 RGB565 无触摸（同上，模组不带触摸）
//     - lcd_panel_jd9366_10_1in  10.1 寸 800x1280 RGB565 JD9366T 触摸
//     - lcd_panel_jd9365_10_1in  10.1 寸 800x1280 RGB565 无触摸
//     - lcd_panel_fl7703_4in     4    寸 720x720  RGB565 触摸 FT6336U(定制地址 0x48)
//     - lcd_panel_st7703_4in_round 4  寸圆屏 720x720 RGB565 无触摸（8685 模组，厂家专用初始化序列）
//     - lcd_panel_jd9365_5in     5    寸 720x1280 RGB565 无触摸（8862A 模组，厂家专用初始化序列）
//     - lcd_panel_jd9365tx_5_08in 5.08 寸 720x720 RGB565 Jadard In-Cell 触摸（IVO G050PH + JD9365TX）
//     - lcd_panel_jd9365tx_11_6in 11.6 寸 408x1920 RGB888 In-Cell 触摸（GXTI116-I4024E30A-01）
//     - lcd_panel_fl5893_7in    7    寸 1080x1080 RGB888 圆屏，GT9271 触摸（GX070R-40MT-A1）
//     - lcd_panel_fl7707n_9_2in  9.2  寸 462x1920 RGB565 无触摸（AV092K5U-N10 + FL7707N，反扫）
//     - lcd_panel_jd9365da_3_4in 3.4  寸 800x800  RGB565 触摸 GT911（BOE QV034LDQ-N80 + JD9365DA-H3）
//     - lcd_panel_hl034bhd8893ant 3.4 寸圆屏 800x800 RGB888 海量视界 HL034BHD8893ANT 无触摸
//     - lcd_panel_jd9365da_3_49in 3.49 寸 640x480 RGB565 无触摸（海量视界 HL035BVG8899ANT + JD9365DA-H3 最小初始化）
//     - lcd_panel_gh7002_4_5in   4.5  寸 1024x768 RGB888 无触摸（海量视界 HL045SG001-M / ZH043IA-02A + GH7002-01）
//     - lcd_panel_hl040bhd8904act 4 寸 720x720 RGB888 海量视界 JD9365DA-H3 触摸 FT6336U
//     - lcd_panel_jd9365da_4in   4    寸 720x720  RGB565 触摸 GT911（BOE QV040LDQ-N80 + JD9365DA-H3）
//     - lcd_panel_jd9365tn_9_3in 9.3  寸 600x1600 RGB565 In-Cell 触摸 0x68（天马 TM093XYKS01-00 / 高信 GX093-I4018E30A-05 + JD9365TN，长条）
//     - lcd_panel_jd9366tc_10_25in 10.25 寸 720x1920 RGB888 In-Cell 触摸 0x68（INX A325 + JD9366TC，长条）
//     - lcd_panel_jd9366tc_12_3in 12.3 寸 720x1920 RGB888 In-Cell 触摸 0x68（高信 GX123-40MB-A1 + JD9366TC，长条）
//     - lcd_panel_fl51277_10_2in 10.2 寸 440x1920 RGB888 TDDI 触摸 Sitronix 0x55（高信 GX1011S20217 + FL51277，长条）
//     - lcd_panel_st7701s_4_58in 4.58 寸 320x960 RGB565 无触摸（海量视界 HL046AQV8844ANT + ST7701S，长条）
//     - lcd_panel_fl7707_6_9in   6.9  寸 280x1424 RGB565 无触摸（海量视界 HL070BFW8639ANT + FL7707-G5，长条）
//     - lcd_panel_hd69005_6_9in  6.9  寸 280x1424 RGB565 触摸 GT9110（华迪创显 HD69005C30-V1，长条）
//     - lcd_panel_gc9503_6_36in  6.36 寸 360x960 RGB565 无触摸（JBS636VAN01-P2 + GC9503，长条）
//
//   新增屏：在 display/panels/ 添加适配，在 display/lcd_panel.h 加 extern，在 main/CMakeLists.txt 登记源码，再改这里。
//   GX076F-30MB-A1：lcd_panel_hx8279_7_6in，7.6 寸 1200x1200 RGB888，触摸 GT911，约 32.18Hz 配置。
//   GX076-30MB-A1：lcd_panel_ili9881c_7_6in，7.6 寸 800x800 RGB888，无触摸。
//   GX076-30MB-A1：lcd_panel_ili9881c_7_6in_gt911，7.6 寸 800x800 RGB888，GT911 触摸。
#pragma once

#include "display/lcd_panel.h"

// ====== 在这里选择当前使用的屏幕 ======
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9366_10_1in
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9365_10_1in
// #define LCD_PANEL_ACTIVE   lcd_panel_fl7703_4in
// #define LCD_PANEL_ACTIVE   lcd_panel_gx610_12in
// #define LCD_PANEL_ACTIVE   lcd_panel_gx610_12in_notouch
// #define LCD_PANEL_ACTIVE   lcd_panel_st7701_2_1in
// #define LCD_PANEL_ACTIVE   lcd_panel_st7701s_2_8in
// #define LCD_PANEL_ACTIVE   lcd_panel_st7701_2_76in
// #define LCD_PANEL_ACTIVE   lcd_panel_axs15260_6_2in
// #define LCD_PANEL_ACTIVE   lcd_panel_st7703_4in
// #define LCD_PANEL_ACTIVE   lcd_panel_st7703_4in_round
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9365_5in
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9365tx_5_08in
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9365tx_11_6in
// #define LCD_PANEL_ACTIVE   lcd_panel_fl5893_7in
// #define LCD_PANEL_ACTIVE   lcd_panel_fl7707n_9_2in
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9365da_3_4in
#define LCD_PANEL_ACTIVE   lcd_panel_hl034bhd8893ant
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9365da_3_49in
// #define LCD_PANEL_ACTIVE   lcd_panel_gh7002_4_5in
// #define LCD_PANEL_ACTIVE   lcd_panel_hl040bhd8904act
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9365da_4in
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9365tn_9_3in
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9366tc_10_25in
// #define LCD_PANEL_ACTIVE   lcd_panel_jd9366tc_12_3in
// #define LCD_PANEL_ACTIVE   lcd_panel_fl51277_10_2in
// #define LCD_PANEL_ACTIVE   lcd_panel_fl7707_6_9in
// #define LCD_PANEL_ACTIVE   lcd_panel_hd69005_6_9in
// #define LCD_PANEL_ACTIVE   lcd_panel_st7701s_4_58in
// #define LCD_PANEL_ACTIVE   lcd_panel_gc9503_6_36in
// #define LCD_PANEL_ACTIVE   lcd_panel_hx8279_7_6in
// #define LCD_PANEL_ACTIVE   lcd_panel_ili9881c_7_6in
// #define LCD_PANEL_ACTIVE   lcd_panel_ili9881c_7_6in_gt911
