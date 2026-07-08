/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * USB 副屏（显示-only）对外入口。
 */
#pragma once

#include "esp_err.h"
#include "esp_lcd_panel_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 启动 USB 副屏功能：把已初始化的面板作为 Windows 扩展显示器。
 *
 * 内部完成：绑定面板+JPEG 解码器 -> 初始化 TinyUSB(Vendor) -> 启动接收/显示任务。
 * 调用前需先用 st7703_lcd_init() 创建好面板。
 *
 * @param panel 已创建的 ST7703 面板句柄
 * @return ESP_OK 成功
 */
esp_err_t usb_screen_start(esp_lcd_panel_handle_t panel);

#ifdef __cplusplus
}
#endif
