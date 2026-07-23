/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "tusb.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 TinyUSB 设备（仅 Vendor 接口）并启动接收/显示任务。
 */
esp_err_t app_usb_init(void);

/**
 * @brief 启动 Vendor 数据接收任务（收 JPEG 帧 -> 显示）。
 */
esp_err_t app_vendor_init(void);

#if CFG_TUD_HID
#include "usb_descriptors.h"

/**
 * @brief 启动 HID 触摸报文发送层（队列 + 发送任务）。
 */
esp_err_t app_hid_init(void);

/**
 * @brief 投递一条触摸报文（由触摸任务调用，异步发送）。
 */
void tinyusb_hid_touch_report(const hid_report_t *report);
#endif

#ifdef __cplusplus
}
#endif
