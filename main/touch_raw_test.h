// -*- coding: utf-8 -*-
// 纯驱动多点触摸验证入口（不建 DSI / 不启动 LVGL）。见 touch_raw_test.c 头部说明。
#pragma once

#include "driver/gpio.h"

#include "lcd_panel.h"

#ifdef __cplusplus
extern "C" {
#endif

// 打共用复位脉冲 → 创建触摸驱动 → 开逐帧逐点日志 → 常驻循环。不返回。
void touch_raw_test_run(gpio_num_t shared_rst, gpio_num_t backlight,
                        const lcd_touch_pins_t *pins);

#ifdef __cplusplus
}
#endif
