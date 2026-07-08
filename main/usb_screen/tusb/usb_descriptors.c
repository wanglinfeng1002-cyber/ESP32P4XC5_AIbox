/*
 * SPDX-FileCopyrightText: 2019 Ha Thach (tinyusb.org)
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: MIT
 *
 * 显示-only USB 副屏描述符实现：仅 Vendor 接口，PID 默认 0x2987。
 * Vendor 字符串描述符里携带分辨率/JPEG质量/帧率/帧上限，供 Windows IDD 驱动解析。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tusb.h"
#include "tusb_config.h"
#include "usb_descriptors.h"
#include "sdkconfig.h"

//--------------------------------------------------------------------+
// Device Descriptors
//--------------------------------------------------------------------+
tusb_desc_device_t const desc_device = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0200,

    .bDeviceClass       = TUSB_CLASS_UNSPECIFIED,
    .bDeviceSubClass    = TUSB_CLASS_UNSPECIFIED,
    .bDeviceProtocol    = TUSB_CLASS_UNSPECIFIED,

    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,

    .idVendor           = USB_VID,
    .idProduct          = USB_PID,
    .bcdDevice          = 0x0101,

    .iManufacturer      = 0x01,
    .iProduct           = 0x02,
    .iSerialNumber      = 0x03,

    .bNumConfigurations = 0x01
};

// Invoked when received GET DEVICE DESCRIPTOR
uint8_t const *tud_descriptor_device_cb(void)
{
    return (uint8_t const *) &desc_device;
}

enum {
    STR_INDEX_VENDOR = 4,
};

//--------------------------------------------------------------------+
// Configuration Descriptor
//--------------------------------------------------------------------+
#define CONFIG_TOTAL_LEN    (TUD_CONFIG_DESC_LEN + TUD_VENDOR_DESC_LEN)

uint8_t const desc_fs_configuration[] = {
    // Config number, interface count, string index, total length, attribute, power in mA
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, 0, 100),
    // Interface number, string index, EP Out & IN address, EP size
    // CFG_TUD_VENDOR_EPSIZE 在 HS 下即为 512，P4 恒以 HS 枚举，无需单独 HS 描述符。
    TUD_VENDOR_DESCRIPTOR(ITF_NUM_VENDOR, STR_INDEX_VENDOR, EPNUM_VENDOR, 0x80 | EPNUM_VENDOR, CFG_TUD_VENDOR_EPSIZE),
};

// Invoked when received GET CONFIGURATION DESCRIPTOR
uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
    (void) index;
    return desc_fs_configuration;
}

//--------------------------------------------------------------------+
// String Descriptors
//--------------------------------------------------------------------+
#define _STRINGIFY(x)   #x
#define STRINGIFY(s)    _STRINGIFY(s)

// 驱动通过该字符串识别分辨率/编码参数，格式沿用官方示例：
// "<target>udisp0_R<H>x<W>_Ejpg<Q>_Fps<F>_Bl<LIMIT>"
#define VENDOR_STR \
        CONFIG_IDF_TARGET \
        "udisp0_" \
        "R" \
        STRINGIFY(CONFIG_USB_EXTEND_SCREEN_HEIGHT) \
        "x" \
        STRINGIFY(CONFIG_USB_EXTEND_SCREEN_WIDTH) \
        "_" \
        "Ejpg" \
        STRINGIFY(CONFIG_USB_EXTEND_SCREEN_JPEG_QUALITY) \
        "_Fps" \
        STRINGIFY(CONFIG_USB_EXTEND_SCREEN_MAX_FPS) \
        "_Bl" \
        STRINGIFY(CONFIG_USB_EXTEND_SCREEN_FRAME_LIMIT_B)

// array of pointer to string descriptors
char const *string_desc_arr [] = {
    (const char[]) { 0x09, 0x04 },    // 0: 语言 English (0x0409)
    USB_MANUFACTURER,                 // 1: Manufacturer
    "ESP_Extern_Screen",              // 2: Product
    "012-2021",                       // 3: Serial
    VENDOR_STR,                       // 4: Vendor Interface
};

static uint16_t _desc_str[64];

// Invoked when received GET STRING DESCRIPTOR request
uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    (void) langid;

    uint8_t chr_count;

    if (index == 0) {
        memcpy(&_desc_str[1], string_desc_arr[0], 2);
        chr_count = 1;
    } else {
        if (!(index < sizeof(string_desc_arr) / sizeof(string_desc_arr[0]))) {
            return NULL;
        }

        const char *str = (char *)string_desc_arr[index];

        chr_count = (uint8_t) strlen(str);
        if (chr_count > 63) {
            chr_count = 63;
        }

        for (uint8_t i = 0; i < chr_count; i++) {
            _desc_str[1 + i] = str[i];
        }
    }

    _desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * chr_count + 2));

    return _desc_str;
}
