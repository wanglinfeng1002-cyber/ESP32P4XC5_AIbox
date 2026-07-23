/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * USB 副屏（显示-only）对外入口。
 */
#pragma once

#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_lcd_panel_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 启动 USB 副屏功能：把已初始化的面板作为 Windows 扩展显示器。
 *
 * 内部完成：绑定面板+JPEG 解码器 -> 初始化 TinyUSB(Vendor) -> 启动接收/显示任务。
 * 调用前需先用 axs15260_lcd_init() 创建好 AXS15260D DPI 面板。
 *
 * @param panel 已创建的 AXS15260D DPI 面板句柄
 * @param i2c_bus 触摸所在的 I2C 总线（与 AXP2101 共享；传 NULL 则不启用触摸）
 * @return ESP_OK 成功
 */
esp_err_t usb_screen_start(esp_lcd_panel_handle_t panel,
                           i2c_master_bus_handle_t i2c_bus);

#ifdef __cplusplus
}
#endif
