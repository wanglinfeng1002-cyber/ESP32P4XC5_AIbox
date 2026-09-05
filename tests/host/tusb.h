#pragma once
#include <stdbool.h>
#include <stdint.h>
#define CFG_TUD_HID 1
#define CFG_TUD_MSC 1
typedef enum { HID_REPORT_TYPE_INPUT = 1, HID_REPORT_TYPE_FEATURE = 3 } hid_report_type_t;
bool tud_mounted(void);
bool tud_suspended(void);
bool tud_hid_n_ready(uint8_t instance);
bool tud_hid_n_report(uint8_t instance, uint8_t report_id, const void *report, uint16_t len);
