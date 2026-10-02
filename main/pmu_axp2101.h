// -*- coding: utf-8 -*-
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief AXP2101 中断功能测试（从 dual-panel-dual-camera 分支的 pmu_axp2101 移植，去掉了摄像头供电部分）。
 *
 * 本分支只做两件事：
 *   1. 挂载 AXP2101（I2C 地址 0x34，默认 I2C1：SDA=IO28，SCL=IO29），只读寄存器打印电源状态，
 *      **不设置、不使能任何 DCDC/LDO 输出**，各路电压保持芯片/硬件上电默认；
 *   2. 打开按键/VBUS/电池/充电等中断，用 AXP_IRQ（默认 IO6，低有效开漏）触发 GPIO 下降沿中断，
 *      在任务里读 INTSTS1~3 解码打印并清除，验证中断线是否接通。
 */

#include "driver/i2c_master.h"

/**
 * @brief 建立 I2C 总线、识别 AXP2101、配置中断并启动监听任务。失败只返回错误，不影响其他模块。
 */
esp_err_t axp2101_irq_test_start(gpio_num_t sda, gpio_num_t scl, gpio_num_t irq_gpio);

/**
 * @brief 获取 I2C1 总线句柄
 */
i2c_master_bus_handle_t pmu_axp2101_get_i2c_bus(void);

#ifdef __cplusplus

}
#endif
