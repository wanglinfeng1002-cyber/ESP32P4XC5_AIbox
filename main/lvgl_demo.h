// -*- coding: utf-8 -*-
// 通用 LVGL 启动：按面板描述表接入显示与触摸，统一加载 LVGL widgets。
// 与具体屏型号无关，所有差异从 lcd_panel_desc_t 读取。
#pragma once

#include "esp_err.h"
#include "esp_lcd_types.h"

#include "lcd_panel.h"
#include "gx610_dock.h"

#ifdef __cplusplus
extern "C" {
#endif

// 用面板描述 + 已建好的面板句柄启动 LVGL（含触摸，触摸失败不影响显示），
// 通用面板加载 widgets，提供背光回调时加载 GX610 Dock。
esp_err_t lvgl_start(const lcd_panel_desc_t *panel_desc,
                     esp_lcd_panel_handle_t panel,
                     esp_lcd_panel_handle_t control_panel,
                     esp_lcd_panel_io_handle_t io,
                     const lcd_touch_pins_t *tp_pins,
                     gx610_backlight_cb_t set_dock_backlight);

#ifdef __cplusplus
}
#endif
