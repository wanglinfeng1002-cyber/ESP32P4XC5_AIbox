// -*- coding: utf-8 -*-
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_panel_ops.h"
#include "lvgl.h"

esp_err_t board_display_init(void);
esp_err_t board_display_backlight_set(uint8_t percent);
esp_lcd_panel_handle_t board_display_get_panel(void);
lv_display_t *board_display_get_lvgl_display(void);
bool board_display_panel_lock(uint32_t timeout_ms);
void board_display_panel_unlock(void);
void board_display_perf_set_page(const char *page_name);
void board_display_perf_record_direct_frame(const char *source,
                                            uint32_t pixels,
                                            uint32_t bytes,
                                            int64_t total_us);
