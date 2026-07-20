// -*- coding: utf-8 -*-
/*
 * SPDX-FileCopyrightText: 2026
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ESP_LCD_TOUCH_IO_I2C_JD9366_ADDRESS 0x68

/** JD9366T BackDoor 协议使用 32 位寄存器地址，I2C 地址固定为 0x68。 */
#define ESP_LCD_TOUCH_IO_I2C_JD9366_CONFIG()       \
    {                                               \
        .dev_addr = ESP_LCD_TOUCH_IO_I2C_JD9366_ADDRESS, \
        .control_phase_bytes = 1,                   \
        .dc_bit_offset = 0,                         \
        .lcd_cmd_bits = 32,                         \
        .lcd_param_bits = 8,                        \
        .flags = { .disable_control_phase = 1 },    \
    }

/**
 * @brief 创建 JD9366T I2C 触摸设备
 *
 * 驱动适配 ESP-IDF 5.5.4 的 esp_lcd_touch 1.2.x。若 LCD 与触摸共用复位脚，
 * config->rst_gpio_num 必须传 GPIO_NUM_NC，由板级 LCD 初始化统一完成复位。
 */
esp_err_t esp_lcd_touch_new_i2c_jd9366(esp_lcd_panel_io_handle_t io,
                                        const esp_lcd_touch_config_t *config,
                                        esp_lcd_touch_handle_t *out_touch);

#ifdef __cplusplus
}
#endif
