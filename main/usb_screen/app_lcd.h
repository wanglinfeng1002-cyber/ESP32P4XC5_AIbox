/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * USB 副屏显示层：接管本工程已初始化的 AXS15260D 452x1280 面板，
 * 把 Windows 1280x452 横屏帧旋转并转换为 RGB888 后直写 DPI 面板。
 */

#ifndef USB_SCREEN_APP_LCD_H
#define USB_SCREEN_APP_LCD_H

#include "esp_err.h"
#include "esp_lcd_panel_ops.h"
#include "axs15260_lcd.h"

#ifdef __cplusplus
extern "C" {
#endif

// 面板物理坐标为竖屏 452x1280；USB 描述符向 Windows 提供横屏 1280x452。
#define EXAMPLE_LCD_H_RES                   (AXS15260_LCD_H_RES)
#define EXAMPLE_LCD_V_RES                   (AXS15260_LCD_V_RES)
#define EXAMPLE_LCD_BIT_PER_PIXEL           (24)   // RGB888

/**
 * @brief 初始化显示层：绑定 DPI 面板，创建 JPEG 解码器和 RGB888 条带缓冲。
 *
 * @param panel 由 axs15260_lcd_init() 创建的 DPI 面板句柄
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
