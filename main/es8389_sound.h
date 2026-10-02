// -*- coding: utf-8 -*-
// ES8389 音频驱动：开机提示音播放
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 ES8389 音频 Codec 及 I2S 输出
 * 
 * @param i2c0_bus 已创建的 I2C0 总线句柄（若为 NULL 则内部自建）
 * @return esp_err_t ESP_OK 成功
 */
esp_err_t es8389_sound_init(i2c_master_bus_handle_t i2c0_bus);

/**
 * @brief 播放开机提示音（双音和弦，播放后自动关闭 PA 防底噪）
 * 
 * @return esp_err_t ESP_OK 成功
 */
esp_err_t es8389_sound_play_boot_sound(void);

#ifdef __cplusplus
}
#endif
