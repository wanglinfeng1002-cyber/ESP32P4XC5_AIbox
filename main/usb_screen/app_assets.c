/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * assets FAT 分区（wear levelling）：MSC 直接按 WL 扇区读写，
 * 与 esp_vfs_fat 挂载共存（互斥锁串行化）。移植自 usb_extend_screen 范例。
 */

#include "app_assets.h"

#include <inttypes.h>
#include <string.h>
#include <sys/param.h>

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "wear_levelling.h"

#define ASSETS_PARTITION_LABEL "assets"

static const char *TAG = "usb_screen_assets";
static wl_handle_t s_wl_handle = WL_INVALID_HANDLE;
static SemaphoreHandle_t s_assets_lock;
static bool s_assets_ready;

esp_err_t app_assets_init(void)
{
    if (s_assets_ready) {
        return ESP_OK;
    }

    if (s_assets_lock == NULL) {
        s_assets_lock = xSemaphoreCreateMutex();
        ESP_RETURN_ON_FALSE(s_assets_lock != NULL, ESP_ERR_NO_MEM, TAG,
                            "创建 assets 互斥锁失败");
    }

    const esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 4,
        .allocation_unit_size = 0,
        .disk_status_check_enable = false,
        .use_one_fat = false,
    };

    esp_err_t ret = esp_vfs_fat_spiflash_mount_rw_wl(APP_ASSETS_MOUNT_POINT,
                                                     ASSETS_PARTITION_LABEL,
                                                     &mount_config,
                                                     &s_wl_handle);
    ESP_RETURN_ON_ERROR(ret, TAG, "挂载 assets FAT 分区失败");
    s_assets_ready = true;

    ESP_LOGI(TAG, "assets 分区已挂载：%s，扇区数=%" PRIu32 "，扇区=%u字节",
             APP_ASSETS_MOUNT_POINT,
             app_assets_msc_block_count(),
             app_assets_msc_block_size());
    return ESP_OK;
}

static bool assets_lock(TickType_t ticks)
{
    return s_assets_lock != NULL &&
           xSemaphoreTake(s_assets_lock, ticks) == pdTRUE;
}

static void assets_unlock(void)
{
    if (s_assets_lock) {
        xSemaphoreGive(s_assets_lock);
    }
}

bool app_assets_msc_ready(void)
{
    return s_assets_ready && s_wl_handle != WL_INVALID_HANDLE;
}

uint16_t app_assets_msc_block_size(void)
{
    if (s_wl_handle == WL_INVALID_HANDLE) {
        return 512;
    }
    return (uint16_t)wl_sector_size(s_wl_handle);
}

uint32_t app_assets_msc_block_count(void)
{
    if (s_wl_handle == WL_INVALID_HANDLE) {
        return 0;
    }
    const size_t block_size = wl_sector_size(s_wl_handle);
    return block_size ? (uint32_t)(wl_size(s_wl_handle) / block_size) : 0;
}

esp_err_t app_assets_msc_read(uint32_t lba, uint32_t offset,
                              void *buffer, uint32_t bufsize)
{
    ESP_RETURN_ON_FALSE(buffer != NULL, ESP_ERR_INVALID_ARG, TAG, "读缓冲为空");
    ESP_RETURN_ON_FALSE(app_assets_msc_ready(), ESP_ERR_INVALID_STATE, TAG,
                        "assets MSC 未就绪");

    const size_t block_size = wl_sector_size(s_wl_handle);
    const size_t addr = (size_t)lba * block_size + offset;
    ESP_RETURN_ON_FALSE(addr + bufsize <= wl_size(s_wl_handle),
                        ESP_ERR_INVALID_SIZE, TAG, "MSC 读越界");

    ESP_RETURN_ON_FALSE(assets_lock(pdMS_TO_TICKS(1000)), ESP_ERR_TIMEOUT, TAG,
                        "MSC 读取锁超时");
    esp_err_t ret = wl_read(s_wl_handle, addr, buffer, bufsize);
    assets_unlock();
    return ret;
}

esp_err_t app_assets_msc_write(uint32_t lba, uint32_t offset,
                               const void *buffer, uint32_t bufsize)
{
    ESP_RETURN_ON_FALSE(buffer != NULL, ESP_ERR_INVALID_ARG, TAG, "写缓冲为空");
    ESP_RETURN_ON_FALSE(app_assets_msc_ready(), ESP_ERR_INVALID_STATE, TAG,
                        "assets MSC 未就绪");

    const size_t block_size = wl_sector_size(s_wl_handle);
    size_t addr = (size_t)lba * block_size + offset;
    const size_t end_addr = addr + bufsize;
    const uint8_t *src = (const uint8_t *)buffer;
    ESP_RETURN_ON_FALSE(offset < block_size, ESP_ERR_INVALID_SIZE, TAG,
                        "MSC 写偏移越界");
    ESP_RETURN_ON_FALSE(end_addr <= wl_size(s_wl_handle), ESP_ERR_INVALID_SIZE,
                        TAG, "MSC 写越界");

    ESP_RETURN_ON_FALSE(assets_lock(pdMS_TO_TICKS(1000)), ESP_ERR_TIMEOUT, TAG,
                        "MSC 写入锁超时");
    uint8_t *sector_buf = heap_caps_malloc(block_size,
                                           MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!sector_buf) {
        assets_unlock();
        return ESP_ERR_NO_MEM;
    }

    // 读-改-擦-写整扇区，支持任意偏移的部分写。
    esp_err_t ret = ESP_OK;
    while (addr < end_addr) {
        const size_t sector_addr = (addr / block_size) * block_size;
        const size_t sector_offset = addr - sector_addr;
        const size_t chunk = MIN(block_size - sector_offset, end_addr - addr);

        ret = wl_read(s_wl_handle, sector_addr, sector_buf, block_size);
        if (ret != ESP_OK) {
            break;
        }
        memcpy(sector_buf + sector_offset, src, chunk);

        ret = wl_erase_range(s_wl_handle, sector_addr, block_size);
        if (ret != ESP_OK) {
            break;
        }
        ret = wl_write(s_wl_handle, sector_addr, sector_buf, block_size);
        if (ret != ESP_OK) {
            break;
        }

        addr += chunk;
        src += chunk;
    }

    heap_caps_free(sector_buf);
    assets_unlock();
    return ret;
}
