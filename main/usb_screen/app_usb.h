/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "tusb.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 TinyUSB 复合设备并启动接收任务。
 */
esp_err_t app_usb_init(void);

/**
 * @brief 启动 Vendor 数据接收任务（收 JPEG 帧 -> 显示）。
 */
esp_err_t app_vendor_init(void);
void app_vendor_deinit(void);
void app_vendor_reset(void);
void app_vendor_poll(void);

#if CFG_TUD_HID
#include "usb_descriptors.h"

/**
 * @brief 启动 HID 触摸报文发送层（队列 + 发送任务）。
 */
esp_err_t app_hid_init(void);

/**
 * @brief 投递一条触摸报文（由触摸任务调用，异步发送）。
 */
bool tinyusb_hid_touch_report(const hid_report_t *report);
void app_hid_reset(void);
void app_hid_poll(void);
void app_hid_deinit(void);
#endif

#ifdef __cplusplus
}
#endif
