// -*- coding: utf-8 -*-
#ifndef _SILA_ST7701_2_8IN_DISPLAY_H_
#define _SILA_ST7701_2_8IN_DISPLAY_H_

#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t sila_st7701_2_8in_create(esp_lcd_panel_io_handle_t *out_panel_io,
                                   esp_lcd_panel_handle_t *out_panel);

#ifdef __cplusplus
}
#endif

#endif // _SILA_ST7701_2_8IN_DISPLAY_H_
