// -*- coding: utf-8 -*-
// 通用 LVGL 启动：按面板描述表接入 esp_lvgl_port 显示 + 触摸，加载 LVGL demo。
// 与具体屏型号无关，所有差异从 lcd_panel_desc_t 读取。
#pragma once

#include "esp_err.h"
#include "esp_lcd_types.h"

#include "lcd_panel.h"
#include "lcd_panel_select.h"

#ifdef __cplusplus
extern "C" {
#endif

// ====== 📊 缓冲基准测试开关（改为 1 后重新编译）======
// 1 = 跑 lv_demo_benchmark（固定场景跑分，用于横向对比缓冲配置 / PPA 开关）
// 0 = 跑 lv_demo_widgets（日常默认界面）
//
// 调参对比方法：改 lcd_panel_desc_t 里的 buffer_px / double_buffer / buff_spiram /
// direct_mode / sw_rotate，或开关 CONFIG_LVGL_PORT_ENABLE_PPA，重新编译烧录，
// 对比串口打印的「基准配置」行 + 屏幕右下角 FPS/CPU 悬浮层（LV_USE_PERF_MONITOR）。
// 注意：跑分对比必须固定同一块屏、同一份 demo，只改一个变量。
#ifndef LVGL_DEMO_BENCHMARK
#define LVGL_DEMO_BENCHMARK  0
#endif

// ====== 🎹 启动界面选择（LVGL_DEMO_BENCHMARK=1 时本开关无效）======
// 1 = 条形屏桌面钢琴（ui_piano.c，为 1920x140 设计）
// 0 = lv_demo_widgets
// 默认跟随面板自动判定：仅 12 寸 GX610 条形屏加载钢琴，其余面板跑 widgets。
// 如需强制覆盖，在编译参数里显式定义 LVGL_APP_PIANO=0/1。
#ifndef LVGL_APP_PIANO
#define LVGL_APP_PIANO  LCD_PANEL_ACTIVE_IS_GX610
#endif

// ====== 📟 条形屏展示界面（LVGL_DEMO_BENCHMARK=1 或 LVGL_APP_PIANO=1 时本开关无效）======
// 1 = 无触摸条形屏展示界面（ui_strip.c，为 1920x140 设计，纯自动动画，无需输入）
// 默认仅无触摸 GX610 启用；如需强制覆盖，在编译参数里显式定义 LVGL_APP_STRIP=0/1。
#ifndef LVGL_APP_STRIP
#define LVGL_APP_STRIP  LCD_PANEL_ACTIVE_IS_STRIP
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
