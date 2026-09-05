#pragma once
#include <stddef.h>
#include "esp_err.h"
#include "esp_partition.h"
typedef int wl_handle_t;
#define WL_INVALID_HANDLE (-1)
esp_err_t wl_mount(const esp_partition_t *partition, wl_handle_t *handle);
esp_err_t wl_unmount(wl_handle_t handle);
size_t wl_size(wl_handle_t handle);
size_t wl_sector_size(wl_handle_t handle);
esp_err_t wl_read(wl_handle_t handle, size_t address, void *buffer, size_t size);
esp_err_t wl_write(wl_handle_t handle, size_t address, const void *buffer, size_t size);
esp_err_t wl_erase_range(wl_handle_t handle, size_t address, size_t size);
