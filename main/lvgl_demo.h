// -*- coding: utf-8 -*-
// 通用 LVGL 启动：按面板描述表接入 esp_lvgl_port 显示 + 触摸，加载 lv_demo_widgets。
// 与具体屏型号无关，所有差异从 lcd_panel_desc_t 读取。
#pragma once

#include "esp_err.h"
#include "esp_lcd_types.h"

#include "lcd_panel.h"

#ifdef __cplusplus
extern "C" {
#endif

// 用面板描述 + 已建好的面板句柄启动 LVGL（含触摸，触摸失败不影响显示），
// 并加载 lv_demo_widgets。LVGL 刷新由 esp_lvgl_port 后台任务负责。
esp_err_t lvgl_start(const lcd_panel_desc_t *panel_desc,
                     esp_lcd_panel_handle_t panel,
                     esp_lcd_panel_handle_t control_panel,
                     esp_lcd_panel_io_handle_t io,
                     const lcd_touch_pins_t *tp_pins);

#ifdef __cplusplus
}
#endif
