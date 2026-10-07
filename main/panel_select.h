// -*- coding: utf-8 -*-
// 面板二选一：把选中屏的分辨率、初始化函数、背光函数统一成 PANEL_* 名字，
// 其余代码（main.c / usb_screen/*）只认这套名字，不出现具体型号。
//
// 选屏在 menuconfig：Sila USB 副屏 → 面板型号，或直接改 sdkconfig 的
// CONFIG_APP_PANEL_AXS15260_6_2IN / CONFIG_APP_PANEL_ST7701_2_8IN。
//
// 两块屏的关键差异（决定了 PANEL_USB_ROTATION 为什么不同）：
//   6.2 寸 AXS15260D：面板原生竖屏 452x1280，Windows 侧要横屏 1280x452，
//                     所以每帧要 PPA 旋转 90°。
//   2.8 寸 ST7701：480x480 正方形，Windows 侧同样 480x480，无需旋转。
#pragma once

#include "sdkconfig.h"

#if CONFIG_APP_PANEL_ST7701_2_8IN

#include "st7701_lcd.h"
#define PANEL_NAME             "ST7701 2.8 寸"
#define PANEL_COLOR_BYTES      2
#define PANEL_H_RES            480
#define PANEL_V_RES            480
#define panel_lcd_init         st7701_lcd_init
#define panel_lcd_set_backlight st7701_lcd_set_backlight
#define PANEL_USB_ROTATION     PPA_SRM_ROTATION_ANGLE_0

#elif CONFIG_APP_PANEL_JD9365TX_5_08IN

#include "jd9365tx_lcd.h"

#define PANEL_NAME            "JD9365TX 5.08in"
// 色深由面板自己声明（见 jd9365tx_lcd.h），改那一处即可全链路生效：
// DPI 格式、DSI lane 速率、JPEG 解码格式、PPA 色彩模式、framebuffer 大小。
#define PANEL_COLOR_BYTES     JD9365TX_LCD_COLOR_BYTES
#define PANEL_H_RES           JD9365TX_LCD_H_RES
#define PANEL_V_RES           JD9365TX_LCD_V_RES
#define panel_lcd_init        jd9365tx_lcd_init
#define panel_lcd_set_backlight jd9365tx_lcd_set_backlight
// 正方形屏，Windows 帧与面板同向，不旋转
#define PANEL_USB_ROTATION    PPA_SRM_ROTATION_ANGLE_0

#else   // 默认 6.2 寸

#include "axs15260_lcd.h"

#define PANEL_NAME            "AXS15260D 6.2in"
// 本屏走 RGB888：JPEG 直解 24 位，PPA 只旋转不升色深，避免 565 量化色带。
#define PANEL_COLOR_BYTES     3
#define PANEL_H_RES           AXS15260_LCD_H_RES
#define PANEL_V_RES           AXS15260_LCD_V_RES
#define panel_lcd_init        axs15260_lcd_init
#define panel_lcd_set_backlight axs15260_lcd_set_backlight
// 面板竖屏、Windows 横屏，每帧逆时针旋转 90°；若画面颠倒 180° 改 ANGLE_270
#define PANEL_USB_ROTATION    PPA_SRM_ROTATION_ANGLE_90

#endif

// 色深派生量：JPEG 解码输出格式、PPA 色彩模式、每像素位数，全部由
// PANEL_COLOR_BYTES 推出，显示层不再出现写死的 RGB888/RGB565。
#if PANEL_COLOR_BYTES == 2
#define PANEL_JPEG_OUT_FMT    JPEG_DECODE_OUT_FORMAT_RGB565
#define PANEL_PPA_COLOR_MODE  PPA_SRM_COLOR_MODE_RGB565
#define PANEL_BITS_PER_PIXEL  16
#else
#define PANEL_JPEG_OUT_FMT    JPEG_DECODE_OUT_FORMAT_RGB888
#define PANEL_PPA_COLOR_MODE  PPA_SRM_COLOR_MODE_RGB888
#define PANEL_BITS_PER_PIXEL  24
#endif

// 旋转 90/270 时，Windows 帧的宽高与面板宽高是互换关系。
// 供显示层按输入帧尺寸算 PPA 缩放比用。
#if CONFIG_APP_PANEL_JD9365TX_5_08IN || CONFIG_APP_PANEL_ST7701_2_8IN
#define PANEL_WIN_W  PANEL_H_RES
#define PANEL_WIN_H  PANEL_V_RES
#else
#define PANEL_WIN_W  PANEL_V_RES
#define PANEL_WIN_H  PANEL_H_RES
#endif
