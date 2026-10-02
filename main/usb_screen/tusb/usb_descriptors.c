/*
 * SPDX-FileCopyrightText: 2019 Ha Thach (tinyusb.org)
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: MIT
 *
 * USB 副屏复合描述符：Vendor、可选 HID 和 MSC，PID 默认 0x2986。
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
#if CFG_TUD_HID
    STR_INDEX_HID,
#endif
#if CFG_TUD_MSC
    STR_INDEX_MSC,
#endif
};

#if CFG_TUD_HID
// HID 报告描述符：逻辑坐标 = Windows 横屏 宽x高（本工程 1280x452）。
uint8_t const desc_hid_report[] = {
    TUD_HID_REPORT_DESC_TOUCH_SCREEN(REPORT_ID_TOUCH,
                                     CONFIG_USB_EXTEND_SCREEN_WIDTH,
                                     CONFIG_USB_EXTEND_SCREEN_HEIGHT),
};

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance)
{
    (void) instance;
    return desc_hid_report;
}
#endif

//--------------------------------------------------------------------+
// Configuration Descriptor
//--------------------------------------------------------------------+
#define CONFIG_TOTAL_LEN    (TUD_CONFIG_DESC_LEN + TUD_VENDOR_DESC_LEN + \
                             TUD_HID_DESC_LEN * CFG_TUD_HID + \
                             TUD_MSC_DESC_LEN * CFG_TUD_MSC)

#if CFG_TUD_HID
#define USB_HID_DESC(interval) \
    TUD_HID_DESCRIPTOR(ITF_NUM_HID, STR_INDEX_HID, HID_ITF_PROTOCOL_NONE, sizeof(desc_hid_report), \
                       (0x80 | EPNUM_HID_DATA), CFG_TUD_HID_EP_BUFSIZE, interval),
#else
#define USB_HID_DESC(interval)
#endif
#if CFG_TUD_MSC
#define USB_MSC_DESC(packet) \
    TUD_MSC_DESCRIPTOR(ITF_NUM_MSC, STR_INDEX_MSC, EPNUM_MSC, 0x80 | EPNUM_MSC, packet),
#else
#define USB_MSC_DESC(packet)
#endif

// USB 2.0：HS Bulk 最大包长 512，FS 为 64；MSC 的 4 KiB 软件缓冲不能写入 wMaxPacketSize。
// HS 中断间隔以 2^(bInterval-1) 个微帧计，6 对应 4ms；FS 的 4 直接表示 4ms。
#define USB_CONFIG_BODY(packet, interval) \
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, 0, 100), \
    TUD_VENDOR_DESCRIPTOR(ITF_NUM_VENDOR, STR_INDEX_VENDOR, EPNUM_VENDOR, 0x80 | EPNUM_VENDOR, packet), \
    USB_HID_DESC(interval) \
    USB_MSC_DESC(packet)

static const uint8_t desc_fs_configuration[] = {USB_CONFIG_BODY(64, 4)};
static const uint8_t desc_hs_configuration[] = {USB_CONFIG_BODY(512, 6)};

// Invoked when received GET CONFIGURATION DESCRIPTOR
uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
    (void) index;
    return tud_speed_get() == TUSB_SPEED_HIGH ? desc_hs_configuration : desc_fs_configuration;
}

#if CONFIG_USB_HS
uint8_t const *tud_descriptor_other_speed_configuration_cb(uint8_t index)
{
    (void)index;
    static uint8_t descriptor[CONFIG_TOTAL_LEN];
    memcpy(descriptor, tud_speed_get() == TUSB_SPEED_HIGH ? desc_fs_configuration : desc_hs_configuration,
           sizeof(descriptor));
    descriptor[1] = TUSB_DESC_OTHER_SPEED_CONFIG;
    return descriptor;
}

uint8_t const *tud_descriptor_device_qualifier_cb(void)
{
    static const tusb_desc_device_qualifier_t qualifier = {
        .bLength = sizeof(tusb_desc_device_qualifier_t),
        .bDescriptorType = TUSB_DESC_DEVICE_QUALIFIER, .bcdUSB = 0x0200,
        .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE, .bNumConfigurations = 1,
    };
    return (const uint8_t *)&qualifier;
}
#endif

//--------------------------------------------------------------------+
// String Descriptors
//--------------------------------------------------------------------+
#define _STRINGIFY(x)   #x
#define STRINGIFY(s)    _STRINGIFY(s)

// Windows IDD 驱动(win10_idd_xfz1986)只读 iProduct 字符串描述符，并按
// sscanf("R%dx%d") 即 R<宽>x<高> 解析；解析失败会落回默认模式表(1024x600)。
// 因此该串必须放在 Product 位置，且分辨率是 宽x高（官方示例的 高x宽 写法是错的，
// 官方板恰好等于驱动默认 1024x600 才显得"能用"）。
#define VENDOR_STR \
        CONFIG_IDF_TARGET \
        "udisp0_" \
        "R" \
        STRINGIFY(CONFIG_USB_EXTEND_SCREEN_WIDTH) \
        "x" \
        STRINGIFY(CONFIG_USB_EXTEND_SCREEN_HEIGHT) \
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
    VENDOR_STR,                       // 2: Product（IDD 驱动从这里解析分辨率）
    "012-2021",                       // 3: Serial
    VENDOR_STR,                       // 4: Vendor Interface（兼容读接口字符串的驱动变体）
#if CFG_TUD_HID
    "touch",                          // 5: HID 触摸接口
#endif
#if CFG_TUD_MSC
    "assets",                         // 6: MSC 驱动 U 盘接口
#endif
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
