// -*- coding: utf-8 -*-
#pragma once

#include <stdbool.h>

#include "esp_err.h"

/**
 * @brief 在需要时通过 P4 的 SDMMC Host 首次烧录 C5。
 *
 * 调用前必须完成 nvs_flash_init()。函数返回前会释放 SDMMC Host，确保
 * ESP-Hosted 随后可以重新初始化同一个控制器。
 */
esp_err_t c5_sdio_flash_if_needed(bool *did_flash);

/**
 * @brief 将 C5 BOOT/GPIO28 置为正常启动电平。
 */
esp_err_t c5_release_normal_boot(void);
