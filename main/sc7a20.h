// -*- coding: utf-8 -*-
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"


#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief SC7A20 三轴加速度计（士兰微，寄存器与 LIS3DH/LIS2DH 兼容，WHO_AM_I=0x11）。
 *
 * 注意：SC7A20 只有加速度计，没有陀螺仪。挂在 I2C0（SDA=IO7，SCL=IO8），
 * 7 位地址由 SA0 脚决定：0x18（SA0=0）或 0x19（SA0=1），初始化时两者都会探测。
 */

// 一次三轴采样，单位 mg（±2g 量程、高分辨率模式下 1 mg/LSB）
typedef struct {
    int16_t x_mg;
    int16_t y_mg;
    int16_t z_mg;
} sc7a20_sample_t;

/**
 * @brief 建立 I2C 总线、探测地址并把芯片配成 100 Hz / ±2g / 高分辨率连续采样。
 *
 * @param sda I2C SDA 引脚
 * @param scl I2C SCL 引脚
 * @return ESP_OK；ESP_ERR_NOT_FOUND 表示 0x18/0x19 都无应答或 WHO_AM_I 不是 0x11
 */
esp_err_t sc7a20_init(gpio_num_t sda, gpio_num_t scl);

/**
 * @brief 读一次三轴加速度（阻塞，直接读寄存器）。
 */
esp_err_t sc7a20_read(sc7a20_sample_t *out);

/**
 * @brief 返回探测到的 7 位 I2C 地址（未初始化返回 0）。
 */
uint8_t sc7a20_get_addr(void);

/**
 * @brief 获取 I2C0 总线句柄
 */
i2c_master_bus_handle_t sc7a20_get_i2c_bus(void);


/**
 * @brief 启动测试任务：每 500 ms 打印三轴数据，并测试 INT1 到 IO32 的运动中断。
 *        晃动后停稳，重复两次；GPIO 回调只通知任务，任务读取状态并检查高电平恢复为低。
 *        失败只打印错误并返回，不影响其他模块。
 */
esp_err_t sc7a20_test_start(gpio_num_t sda, gpio_num_t scl);

#ifdef __cplusplus
}
#endif
