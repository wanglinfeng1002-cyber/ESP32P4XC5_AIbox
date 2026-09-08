/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

#include "sdkconfig.h"
#include "tusb.h"
#include "tusb_config.h"
#include "usb_descriptors.h"

#define _PID_MAP(itf, n) ((CFG_TUD_##itf) << (n))
#ifndef USB_PID
#define USB_PID (0x4000 | _PID_MAP(CDC, 0) | _PID_MAP(MSC, 1) | \
                 _PID_MAP(HID, 2) | _PID_MAP(MIDI, 3) |          \
                 _PID_MAP(AUDIO, 4) | _PID_MAP(VIDEO, 5) |       \
                 _PID_MAP(VENDOR, 6))
#endif

tusb_desc_device_t const desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_UNSPECIFIED,
    .bDeviceSubClass = TUSB_CLASS_UNSPECIFIED,
    .bDeviceProtocol = TUSB_CLASS_UNSPECIFIED,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = USB_VID,
    .idProduct = USB_PID,
    .bcdDevice = 0x0104,
    .iManufacturer = 0x01,
    .iProduct = 0x02,
    .iSerialNumber = 0x03,
    .bNumConfigurations = 0x01,
};

uint8_t const *tud_descriptor_device_cb(void)
{
    return (uint8_t const *)&desc_device;
}

enum {
    STR_INDEX_VENDOR = 4,
};

#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_VENDOR_DESC_LEN)

uint8_t const desc_fs_configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, 0, 100),
    TUD_VENDOR_DESCRIPTOR(ITF_NUM_VENDOR, STR_INDEX_VENDOR,
                          EPNUM_VENDOR, 0x80 | EPNUM_VENDOR,
                          CFG_TUD_VENDOR_EPSIZE),
};

uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index;
    return desc_fs_configuration;
}

#define _STRINGIFY(x) #x
#define STRINGIFY(s) _STRINGIFY(s)

#define VENDOR_STR CONFIG_IDF_TARGET                         \
    "udisp0_R" STRINGIFY(CONFIG_USB_EXTEND_SCREEN_HEIGHT)    \
    "x" STRINGIFY(CONFIG_USB_EXTEND_SCREEN_WIDTH)            \
    "_Ejpg" STRINGIFY(CONFIG_USB_EXTEND_SCREEN_JPEG_QUALITY) \
    "_Fps" STRINGIFY(CONFIG_USB_EXTEND_SCREEN_MAX_FPS)       \
    "_Bl" STRINGIFY(CONFIG_USB_EXTEND_SCREEN_FRAME_LIMIT_B)

char const *string_desc_arr[] = {
    (const char[]){0x09, 0x04},
    USB_MANUFACTURER,
    "ESP_Extern_Screen",
    "axs15260-1280x452-fps20-20260506",
    VENDOR_STR,
};

static uint16_t _desc_str[96];

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    (void)langid;

    uint8_t chr_count;
    if (index == 0) {
        memcpy(&_desc_str[1], string_desc_arr[0], 2);
        chr_count = 1;
    } else {
        if (index >= sizeof(string_desc_arr) / sizeof(string_desc_arr[0])) {
            return NULL;
        }

        const char *str = string_desc_arr[index];
        chr_count = (uint8_t)strlen(str);
        if (chr_count > 95) {
            chr_count = 95;
        }

        for (uint8_t i = 0; i < chr_count; i++) {
            _desc_str[1 + i] = str[i];
        }
    }

    _desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * chr_count + 2));
    return _desc_str;
}
