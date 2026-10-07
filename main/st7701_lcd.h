// -*- coding: utf-8 -*-
#pragma once
#include <stdbool.h>
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"

// 2.8 寸 ST7701 圆屏；只下发命令，不读取面板 ID。
esp_err_t st7701_lcd_init(esp_lcd_panel_handle_t *out_panel,
                         esp_lcd_panel_io_handle_t *out_io);
void st7701_lcd_set_backlight(bool on);
