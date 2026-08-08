// -*- coding: utf-8 -*-
// 面板描述表：把「哪块屏」收敛成一个描述符，main.c 不再依赖具体面板的宏。
// 新增一块屏 = 写一个 xxx_lcd.c 填出 lcd_panel_desc_t + 在 lcd_panel_select.c 注册。

#pragma once

#include "esp_err.h"
#include "esp_lcd_types.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// 所有已支持面板中的最大分辨率，用于静态分配上限（当前 ST7703 720x720）。
#define LCD_PANEL_MAX_H_RES 720
#define LCD_PANEL_MAX_V_RES 720

typedef struct {
    const char *name;                 // 日志用名字，如 "ST7703-4in"
    uint16_t h_res;                   // 横向像素
    uint16_t v_res;                   // 纵向像素
    // 初始化 DSI 总线 + 面板 + 背光。out_io 可传 NULL。
    esp_err_t (*init)(esp_lcd_panel_handle_t *out_panel, esp_lcd_panel_io_handle_t *out_io);
    void (*set_backlight)(bool on);   // 背光开关，可为 NULL
} lcd_panel_desc_t;

// 各面板自身导出的描述符（定义在对应的 xxx_lcd.c 里）。
extern const lcd_panel_desc_t lcd_panel_st7703_4in;
extern const lcd_panel_desc_t lcd_panel_st7701_2_76in;

// 返回当前 menuconfig 选中的面板描述符，永不为 NULL。
const lcd_panel_desc_t *lcd_panel_get_selected(void);

#ifdef __cplusplus
}
#endif
