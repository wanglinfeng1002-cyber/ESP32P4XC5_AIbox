/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * AXS15260 内置触摸 -> Windows HID 触摸屏。
 */
#pragma once

#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化触摸并接入 USB HID（INT 事件驱动，空闲不读 I2C）。
 *
 * @param i2c_bus 已创建的 I2C 总线（本板触摸与 AXP2101 共享 I2C1）
 */
esp_err_t app_touch_init(i2c_master_bus_handle_t i2c_bus);

#ifdef __cplusplus
}
#endif
