#pragma once

#include "lcd_panel.h"
#include "esp_lcd_jd9365.h"

esp_err_t jd9365da_panel_init(const esp_lcd_dpi_panel_config_t *dpi_config,
                             const jd9365_lcd_init_cmd_t *commands, size_t count,
                             gpio_num_t rst, gpio_num_t bl,
                             esp_lcd_panel_handle_t *out_panel,
                             esp_lcd_panel_handle_t *out_ctrl,
                             esp_lcd_panel_io_handle_t *out_io);
