/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * assets FAT 分区：经 USB MSC 曝露为 U 盘，预置按 Mac/Windows 分类的上位机和驱动文件。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APP_ASSETS_MOUNT_POINT "/assets"

/** 挂载 assets FAT 分区（wear levelling）。失败不致命，MSC 会报无介质。 */
esp_err_t app_assets_init(void);

bool app_assets_msc_ready(void);
uint16_t app_assets_msc_block_size(void);
uint32_t app_assets_msc_block_count(void);
esp_err_t app_assets_msc_read(uint32_t lba, uint32_t offset,
                              void *buffer, uint32_t bufsize);
esp_err_t app_assets_msc_write(uint32_t lba, uint32_t offset,
                               const void *buffer, uint32_t bufsize);

#ifdef __cplusplus
}
#endif
