// -*- coding: utf-8 -*-
#pragma once
#include <stdbool.h>
#include "driver/i2c_master.h"

esp_err_t cst826_touch_init(i2c_master_bus_handle_t bus);
esp_err_t cst826_touch_read(uint16_t *x, uint16_t *y, bool *pressed);
