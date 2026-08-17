// -*- coding: utf-8 -*-
// JD9365TX In-Cell 触摸驱动（Jadard 协议，I2C 0x68）。
//
// 与 esp_lcd_touch_axs15260 同级：只负责 I2C 协议与 INT，不含滤波、不认 HID，
// 上层（usb_screen/app_touch.c）拿到面板原生坐标后统一做防抖与坐标映射。
//
// 协议要点（依据 Jadard 官方文档与厂家参考代码，勿凭直觉改）：
//   - 寄存器读必须用重复起始(Sr)，即 i2c_master_transmit_receive，不能 STOP 后再读；
//   - SRAM 区(0x2xxxxxxx)用裸 4 字节地址读，不发 F3、不进 backdoor，
//     地址后 STOP + 50us 再重新 START；
//   - 硬件寄存器区(0x4xxxxxxx)才走 backdoor + F3 + option 0x03。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// 触摸上报的原生坐标范围（与面板一致）
#define JD9365TX_TOUCH_H_RES  720
#define JD9365TX_TOUCH_V_RES  720

// INT 回调：在 ISR 上下文调用，只能做通知类操作。
typedef void (*jd9365tx_touch_int_cb_t)(void *user_data);

/**
 * @brief 创建触摸驱动（复用已有 I2C 总线）
 *
 * @param i2c_bus  已创建的 I2C 主机总线（本工程与 AXP2101 共用 I2C1）
 * @param int_gpio 触摸中断脚，低有效
 * @note 复位脚与 LCD 共用，必须由面板初始化统一处理，本驱动绝不操作复位。
 */
esp_err_t jd9365tx_touch_new(i2c_master_bus_handle_t i2c_bus, gpio_num_t int_gpio);

/** @brief 注册 INT 回调并使能中断 */
esp_err_t jd9365tx_touch_register_cb(jd9365tx_touch_int_cb_t cb, void *user_data);

/**
 * @brief 读一帧触点
 *
 * @param[out] x       面板原生 X（有触点时有效）
 * @param[out] y       面板原生 Y
 * @param[out] pressed 本帧是否有触点
 * @return ESP_OK 读取成功（含"无触点"）；其他为 I2C 错误
 */
esp_err_t jd9365tx_touch_read(uint16_t *x, uint16_t *y, bool *pressed);

#ifdef __cplusplus
}
#endif
