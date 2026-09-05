/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * USB MSC（U 盘）SCSI 回调：把 assets FAT 分区曝露给 PC，
 * 内含 Windows IDD 驱动安装包。移植自 usb_extend_screen 范例。
 */

#include <inttypes.h>
#include <string.h>

#include "app_assets.h"
#include "esp_log.h"
#include "tusb.h"

#if CFG_TUD_MSC

static const char *TAG = "usb_screen_msc";

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor_id[8],
                        uint8_t product_id[16], uint8_t product_rev[4])
{
    (void)lun;
    const char vid[] = "Sila";
    const char pid[] = "Display Driver";
    const char rev[] = "1.0";

    memset(vendor_id, ' ', 8);
    memset(product_id, ' ', 16);
    memset(product_rev, ' ', 4);
    memcpy(vendor_id, vid, strlen(vid));
    memcpy(product_id, pid, strlen(pid));
    memcpy(product_rev, rev, strlen(rev));
}

bool tud_msc_test_unit_ready_cb(uint8_t lun)
{
    if (!app_assets_msc_ready()) {
        tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3a, 0x00);
        return false;
    }
    return true;
}

void tud_msc_capacity_cb(uint8_t lun, uint32_t *block_count, uint16_t *block_size)
{
    (void)lun;
    *block_count = app_assets_msc_block_count();
    *block_size = app_assets_msc_block_size();
}

int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset,
                          void *buffer, uint32_t bufsize)
{
    (void)lun;
    esp_err_t ret = app_assets_msc_read(lba, offset, buffer, bufsize);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "MSC 读失败：lba=%" PRIu32 " off=%" PRIu32 " size=%" PRIu32 " 原因=%s",
                 lba, offset, bufsize, esp_err_to_name(ret));
        return -1;
    }
    return (int32_t)bufsize;
}

bool tud_msc_is_writable_cb(uint8_t lun)
{
    (void)lun;
    return true;
}

int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset,
                           uint8_t *buffer, uint32_t bufsize)
{
    (void)lun;
    esp_err_t ret = app_assets_msc_write(lba, offset, buffer, bufsize);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "MSC 写失败：lba=%" PRIu32 " off=%" PRIu32 " size=%" PRIu32 " 原因=%s",
                 lba, offset, bufsize, esp_err_to_name(ret));
        return -1;
    }
    return (int32_t)bufsize;
}

bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power_condition,
                           bool start, bool load_eject)
{
    (void)lun;
    (void)power_condition;
    (void)start;
    (void)load_eject;
    return true;
}

int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const scsi_cmd[16],
                        void *buffer, uint16_t bufsize)
{
    (void)buffer;
    (void)bufsize;

    switch (scsi_cmd[0]) {
    default:
        tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);
        return -1;
    }
}

#endif // CFG_TUD_MSC
