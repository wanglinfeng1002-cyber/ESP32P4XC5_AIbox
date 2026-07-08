/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * USB 副屏显示层：接管本工程已初始化的 ST7703 720x720 面板，
 * 硬件 JPEG 解码后直写 DPI framebuffer。
 */

#ifndef USB_SCREEN_APP_LCD_H
#define USB_SCREEN_APP_LCD_H

#include "esp_err.h"
#include "esp_lcd_panel_ops.h"
#include "st7703_lcd.h"

#ifdef __cplusplus
extern "C" {
#endif

// 副屏分辨率跟随物理面板（720x720 正方，横竖无差异，规避官方驱动不支持竖屏的限制）
#define EXAMPLE_LCD_H_RES                   (ST7703_LCD_H_RES)
#define EXAMPLE_LCD_V_RES                   (ST7703_LCD_V_RES)

// ST7703 固定 2 个 DPI framebuffer（见 st7703_lcd.c dpi_config.num_fbs）
#define EXAMPLE_LCD_BUF_NUM                 (2)

#define EXAMPLE_LCD_BIT_PER_PIXEL           (16)   // RGB565
#define EXAMPLE_LCD_BUF_LEN                 (EXAMPLE_LCD_H_RES * EXAMPLE_LCD_V_RES * EXAMPLE_LCD_BIT_PER_PIXEL / 8)

/**
 * @brief 初始化显示层：绑定已创建的面板句柄，取出其 DPI framebuffer，创建 JPEG 解码器。
 *
 * @param panel 由 st7703_lcd_init() 创建的面板句柄
 * @return ESP_OK 成功
 */
esp_err_t app_lcd_init(esp_lcd_panel_handle_t panel);

/**
 * @brief 解码一帧 JPEG 并刷到屏上（由 vendor 接收任务调用）。
 */
void app_lcd_draw(uint8_t *buf, uint32_t len, uint16_t width, uint16_t height);

#ifdef __cplusplus
}
#endif

#endif // USB_SCREEN_APP_LCD_H
