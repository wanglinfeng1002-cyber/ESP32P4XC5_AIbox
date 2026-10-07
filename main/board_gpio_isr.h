// -*- coding: utf-8 -*-
#pragma once
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
// 多个板级外设共享同一个 GPIO ISR 服务。
esp_err_t board_gpio_isr_ensure(void);
#ifdef __cplusplus
}
#endif
