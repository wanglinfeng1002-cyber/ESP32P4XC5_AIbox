/*
 * SPDX-FileCopyrightText: 2020 Jerzy Kasenbreg
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: MIT
 *
 * USB 副屏描述符：Vendor 接口（显示）+ 可选 HID 接口（触摸回传 Windows）。
 */

#pragma once
#include "tusb.h"
#include "sdkconfig.h"

enum {
    ITF_NUM_VENDOR = 0,
#if CFG_TUD_HID
    ITF_NUM_HID,
#endif
#if CFG_TUD_MSC
    ITF_NUM_MSC,
#endif
    ITF_NUM_TOTAL,
};

enum {
    EPNUM_DEFAULT = 0,
    EPNUM_VENDOR,
#if CFG_TUD_HID
    EPNUM_HID_DATA,
#endif
#if CFG_TUD_MSC
    EPNUM_MSC,
#endif
    EPNUM_TOTAL
};

#if CFG_TUD_HID

enum {
    REPORT_ID_TOUCH = 1,
    REPORT_ID_MAX_COUNT,
    REPORT_ID_COUNT
};

// 与 HID 报告描述符逐字段对应的触摸报文（Windows 多点触控数字化仪格式）。
#define HID_TOUCH_MAX_POINTS 5

typedef struct {
    uint8_t press_down;
    uint8_t index;
    uint16_t x;
    uint16_t y;
    uint16_t width;
    uint16_t height;
} __attribute__((packed)) touch_report_t;

typedef struct {
    uint32_t report_id;
    struct {
        touch_report_t data[HID_TOUCH_MAX_POINTS];
        uint8_t cnt;
    } touch_report;
} __attribute__((packed)) hid_report_t;

// 多点触摸屏 HID 报告描述符（源自官方 usb_extend_screen 示例）。
// width/height 为 Windows 逻辑坐标范围：本工程横屏 1280x452。
#define FINGER_USAGE(width, height) \
    HID_USAGE     ( 0x42                                   ),\
    HID_COLLECTION  ( HID_COLLECTION_LOGICAL                 ),\
    HID_USAGE     ( 0x42                                   ),\
    HID_LOGICAL_MIN ( 0x00                                 ),\
    HID_LOGICAL_MAX ( 0x01                                 ),\
    HID_REPORT_SIZE ( 1                                    ),\
    HID_REPORT_COUNT( 1                                    ),\
    HID_INPUT      ( HID_DATA | HID_VARIABLE | HID_ABSOLUTE ),\
    HID_REPORT_COUNT( 7                                    ),\
    HID_INPUT      ( HID_CONSTANT | HID_ARRAY | HID_ABSOLUTE ),\
    HID_REPORT_SIZE ( 8                                    ),\
    HID_USAGE     ( 0x51                                   ),\
    HID_REPORT_COUNT( 1                                    ),\
    HID_INPUT      ( HID_DATA | HID_VARIABLE | HID_ABSOLUTE ),\
    HID_USAGE_PAGE ( HID_USAGE_PAGE_DESKTOP                 ),\
    HID_LOGICAL_MAX_N ( width, 2                           ),\
    HID_REPORT_SIZE ( 16                                    ),\
    HID_UNIT_EXPONENT ( 0x0e                                ),\
    HID_UNIT      ( 0x13                                   ),\
    HID_USAGE     ( 0x30                                   ),\
    HID_PHYSICAL_MIN ( 0                                   ),\
    HID_PHYSICAL_MAX_N ( width, 2                           ),\
    HID_INPUT      ( HID_DATA | HID_VARIABLE | HID_ABSOLUTE ),\
    HID_LOGICAL_MAX_N ( height, 2                           ),\
    HID_PHYSICAL_MAX_N ( height, 2                            ),\
    HID_USAGE     ( 0x31                                   ),\
    HID_INPUT      ( HID_DATA | HID_VARIABLE | HID_ABSOLUTE ),\
    HID_USAGE_PAGE ( HID_USAGE_PAGE_DIGITIZER               ),\
    HID_USAGE     ( 0x48                                   ),\
    HID_USAGE     ( 0x49                                   ),\
    HID_REPORT_COUNT( 2                                    ),\
    HID_INPUT      ( HID_DATA | HID_VARIABLE | HID_ABSOLUTE ),\
    HID_COLLECTION_END, \

#define TUD_HID_REPORT_DESC_TOUCH_SCREEN(report_id, width, height) \
    HID_USAGE_PAGE   ( HID_USAGE_PAGE_DIGITIZER        ),\
    HID_USAGE        ( 0x04                       ),\
    HID_COLLECTION   ( HID_COLLECTION_APPLICATION ),\
      HID_REPORT_ID ( report_id                 ) \
      FINGER_USAGE(width, height) \
      FINGER_USAGE(width, height) \
      FINGER_USAGE(width, height) \
      FINGER_USAGE(width, height) \
      FINGER_USAGE(width, height) \
      HID_USAGE     ( 0x54                                   ),\
      HID_LOGICAL_MAX ( 127                                    ),\
      HID_REPORT_COUNT( 1                                    ),\
      HID_REPORT_SIZE ( 8                                    ),\
      HID_INPUT      ( HID_DATA | HID_VARIABLE | HID_ABSOLUTE ),\
    HID_REPORT_ID ( report_id + 1             ) \
    HID_USAGE (0x55              ),\
    HID_REPORT_COUNT (1               ),\
    HID_LOGICAL_MAX (0x10              ),\
    HID_FEATURE ( HID_DATA | HID_VARIABLE | HID_ABSOLUTE ),\
    HID_COLLECTION_END \

#endif // CFG_TUD_HID
