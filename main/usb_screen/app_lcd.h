/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * USB 副屏显示层：接管本工程已初始化的 DPI 面板，把 Windows 推来的帧
 * 解码、按需旋转并转换为 RGB888 后直写 DPI framebuffer。
 * 具体面板（6.2 寸 / 5.08 寸）由 panel_select.h 决定，本层不认型号。
 */

#ifndef USB_SCREEN_APP_LCD_H
#define USB_SCREEN_APP_LCD_H

#include "esp_err.h"
#include "esp_lcd_panel_ops.h"
#include "panel_select.h"

#ifdef __cplusplus
extern "C" {
#endif

// 面板物理分辨率；Windows 侧尺寸见 CONFIG_USB_EXTEND_SCREEN_WIDTH/HEIGHT。
// 需要旋转的面板（如 6.2 寸）两者是宽高互换关系，正方形屏则相同。
#define EXAMPLE_LCD_H_RES                   (PANEL_H_RES)
#define EXAMPLE_LCD_V_RES                   (PANEL_V_RES)
#define EXAMPLE_LCD_BIT_PER_PIXEL           (PANEL_BITS_PER_PIXEL)

/**
 * @brief 初始化显示层：绑定 DPI 三 framebuffer，预分配两个 JPEG 解码槽位。
 *
 * @param panel 由所选面板初始化函数创建的 DPI 面板句柄
 * @return ESP_OK 成功
 */
esp_err_t app_lcd_init(esp_lcd_panel_handle_t panel);

/**
 * @brief 解码一帧 JPEG 并刷到屏上（由 vendor 接收任务调用）。
 */
void app_lcd_draw(uint8_t *buf, uint32_t len, uint16_t width, uint16_t height,
                   uint32_t session, int64_t received_us);
void app_lcd_set_session(uint32_t session);
// 仅供启动失败回滚：必须先停止 USB 和解码任务。
void app_lcd_deinit(void);

#ifdef __cplusplus
}
#endif

#endif // USB_SCREEN_APP_LCD_H
