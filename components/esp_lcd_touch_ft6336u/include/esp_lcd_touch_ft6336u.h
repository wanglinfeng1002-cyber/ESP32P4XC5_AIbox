/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file esp_lcd_touch_ft6336u.h
 * @brief ESP LCD Touch FT6336U Controller
 */

#pragma once

#include "esp_err.h"
#include "driver/i2c_types.h"
#include "driver/gpio.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief FT6336U触摸驱动句柄类型
 */
typedef struct esp_touch_ft6336u_s *esp_touch_ft6336u_handle_t;

/**
 * @brief FT6336U触摸配置结构体
 */
typedef struct {
    int rst_gpio_num;        /*!< 复位GPIO引脚号，-1表示不使用 */
    int int_gpio_num;        /*!< 中断GPIO引脚号，-1表示不使用 */
    uint16_t x_max;          /*!< 触摸区域的X坐标最大值 */
    uint16_t y_max;          /*!< 触摸区域的Y坐标最大值 */
    bool swap_xy;            /*!< 是否交换X和Y坐标 */
    bool mirror_x;           /*!< 是否镜像X坐标 */
    bool mirror_y;           /*!< 是否镜像Y坐标 */
} esp_touch_ft6336u_config_t;

/**
 * @brief FT6336U I2C配置结构体
 */
typedef struct {
    i2c_port_t i2c_num;      /*!< I2C端口号 */
    int sda_gpio_num;        /*!< SDA引脚号 */
    int scl_gpio_num;        /*!< SCL引脚号 */
    uint32_t i2c_clk_hz;     /*!< I2C时钟频率 */
    uint8_t device_address;  /*!< FT6336U设备地址 */
} esp_touch_ft6336u_i2c_config_t;

/**
 * @brief 触摸点信息结构体
 */
typedef struct {
    uint16_t x;              /*!< X坐标 */
    uint16_t y;              /*!< Y坐标 */
    uint16_t strength;       /*!< 触摸强度 */
} esp_touch_point_t;

/**
 * @brief 创建FT6336U触摸驱动实例
 * 
 * @param i2c_config I2C配置
 * @param touch_config 触摸配置
 * @param handle 返回的触摸句柄
 * @return esp_err_t
 */
esp_err_t esp_touch_ft6336u_new(const esp_touch_ft6336u_i2c_config_t *i2c_config,
                                const esp_touch_ft6336u_config_t *touch_config,
                                esp_touch_ft6336u_handle_t *handle);

/**
 * @brief 删除FT6336U触摸驱动实例
 * 
 * @param handle 触摸句柄
 * @return esp_err_t
 */
esp_err_t esp_touch_ft6336u_del(esp_touch_ft6336u_handle_t handle);

/**
 * @brief 读取触摸数据
 * 
 * @param handle 触摸句柄
 * @return esp_err_t
 */
esp_err_t esp_touch_ft6336u_read_data(esp_touch_ft6336u_handle_t handle);

/**
 * @brief 获取触摸点坐标
 * 
 * @param handle 触摸句柄
 * @param points 触摸点数组
 * @param max_points 最大触摸点数
 * @param actual_points 实际触摸点数
 * @return true 有触摸点
 * @return false 无触摸点
 */
bool esp_touch_ft6336u_get_coordinates(esp_touch_ft6336u_handle_t handle,
                                       esp_touch_point_t *points,
                                       uint8_t max_points,
                                       uint8_t *actual_points);

/**
 * @brief 复位FT6336U芯片
 * 
 * @param handle 触摸句柄
 * @return esp_err_t
 */
esp_err_t esp_touch_ft6336u_reset(esp_touch_ft6336u_handle_t handle);

/**
 * @brief 设置FT6336U触摸灵敏度
 * 
 * @param handle 触摸句柄
 * @param sensitivity 灵敏度等级 (1-5，1最不敏感，5最敏感)
 * @return esp_err_t
 */
esp_err_t esp_touch_ft6336u_set_sensitivity(esp_touch_ft6336u_handle_t handle, uint8_t sensitivity);

/**
 * @brief 默认FT6336U I2C配置
 */
#define ESP_TOUCH_FT6336U_I2C_CONFIG_DEFAULT() {                \
    .i2c_num = I2C_NUM_0,                                        \
    .sda_gpio_num = 26,                                          \
    .scl_gpio_num = 27,                                          \
    .i2c_clk_hz = 400000,                                        \
    .device_address = 0x48,                                      \
}

/**
 * @brief 默认FT6336U触摸配置
 */
#define ESP_TOUCH_FT6336U_CONFIG_DEFAULT() {                    \
    .rst_gpio_num = -1,                                          \
    .int_gpio_num = -1,                                          \
    .x_max = 720,                                                \
    .y_max = 720,                                                \
    .swap_xy = false,                                            \
    .mirror_x = false,                                           \
    .mirror_y = false,                                           \
}

#ifdef __cplusplus
}
#endif 