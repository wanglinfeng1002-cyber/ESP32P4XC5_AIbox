/*
 * SPDX-FileCopyrightText: 2019 Ha Thach (tinyusb.org)
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: MIT
 *
 * USB 副屏的 TinyUSB 配置：Vendor Bulk、可选 HID、MSC，不启用 UAC。
 * 由 esp-iot-solution usb_extend_screen 示例裁剪而来。
 */

#pragma once

#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

//--------------------------------------------------------------------+
// Board / PHY 速度
//--------------------------------------------------------------------+
#if defined(CONFIG_TINYUSB_RHPORT_HS) && defined(CONFIG_IDF_TARGET_ESP32P4)
#   define CFG_TUSB_RHPORT1_MODE    OPT_MODE_DEVICE | OPT_MODE_HIGH_SPEED
#   define CONFIG_USB_HS            1
#elif defined(CONFIG_TINYUSB_RHPORT_HS)
#   define CFG_TUSB_RHPORT0_MODE    OPT_MODE_DEVICE | OPT_MODE_HIGH_SPEED
#   define CONFIG_USB_HS            1
#else
#   define CFG_TUSB_RHPORT0_MODE    OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED
#   define CONFIG_USB_HS            0
#endif

//--------------------------------------------------------------------
// Common Configuration
//--------------------------------------------------------------------
#ifndef CFG_TUSB_MCU
#error CFG_TUSB_MCU must be defined
#endif

#ifndef CFG_TUSB_OS
#define CFG_TUSB_OS           OPT_OS_FREERTOS
#endif

#ifndef ESP_PLATFORM
#define ESP_PLATFORM 1
#endif

// Espressif IDF requires "freertos/" prefix in include path
#if TU_CHECK_MCU(OPT_MCU_ESP32S2, OPT_MCU_ESP32S3, OPT_MCU_ESP32P4, OPT_MCU_ESP32S31)
#define CFG_TUSB_OS_INC_PATH    freertos/
#endif

#ifndef CFG_TUSB_DEBUG
#define CFG_TUSB_DEBUG        1
#endif

// Enable Device stack
#define CFG_TUD_ENABLED       1

#ifndef CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_SECTION
#endif

#ifndef CFG_TUSB_MEM_ALIGN
#define CFG_TUSB_MEM_ALIGN        __attribute__ ((aligned(4)))
#endif

//--------------------------------------------------------------------
// DEVICE CONFIGURATION
//--------------------------------------------------------------------
#ifndef CFG_TUD_ENDPOINT0_SIZE
#define CFG_TUD_ENDPOINT0_SIZE    64
#endif

#define USB_VID                      CONFIG_TUSB_VID
#define USB_PID                      CONFIG_TUSB_PID
#define USB_MANUFACTURER             CONFIG_TUSB_MANUFACTURER
#define USB_PRODUCT                  CONFIG_TUSB_PRODUCT

//------------- CLASS -------------//
/*!< 只保留 Vendor Class 用于接收 JPEG 帧 */
#define CFG_TUD_VENDOR               1
#define VENDOR_BUF_SIZE              CONFIG_USB_HS ? 512 : 64
#define CFG_TUD_VENDOR_RX_BUFSIZE    VENDOR_BUF_SIZE * 10
#define CFG_TUD_VENDOR_TX_BUFSIZE    VENDOR_BUF_SIZE
#ifndef CFG_TUD_VENDOR_EPSIZE
#define CFG_TUD_VENDOR_EPSIZE        VENDOR_BUF_SIZE
#endif

/*!< HID 触摸回传（复合设备需 PID=0x2986，IDD 驱动绑 MI_00） */
#ifdef CONFIG_APP_USB_TOUCH_ENABLE
#define CFG_TUD_HID                  1
#define CFG_TUD_HID_EP_BUFSIZE       64
#else
#define CFG_TUD_HID                  0
#endif
/*!< MSC U 盘：曝露 assets FAT 分区（内含 Windows 驱动安装包） */
#define CFG_TUD_MSC                  1
// MSC 传输缓冲可大于端点最大包长；以 4 KiB 聚合写入，降低 Flash 擦写次数。
#define CFG_TUD_MSC_EP_BUFSIZE       4096

/*!< 不启用 UAC */
#define CFG_TUD_AUDIO                0

#ifdef __cplusplus
}
#endif
