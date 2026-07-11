// -*- coding: utf-8 -*-
// 通用 LVGL 接入层：所有屏相关差异从 lcd_panel_desc_t 读取，本文件零 #if。
// 触摸实现由各屏自带（desc->touch_attach），本文件不关心具体触摸型号。
#include "lvgl_demo.h"

#include "esp_check.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"
#include "demos/lv_demos.h"

static const char *TAG = "lvgl";

esp_err_t lvgl_start(const lcd_panel_desc_t *pd,
                     esp_lcd_panel_handle_t panel,
                     esp_lcd_panel_handle_t control_panel,
                     esp_lcd_panel_io_handle_t io,
                     const lcd_touch_pins_t *tp_pins)
{
    ESP_RETURN_ON_FALSE(pd, ESP_ERR_INVALID_ARG, TAG, "panel_desc 为空");
    ESP_LOGI(TAG, "🔧 初始化 LVGL（%s %lux%lu）", pd->name,
             (unsigned long)pd->h_res, (unsigned long)pd->v_res);
    lv_init();

    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    // lv_demo_widgets 图表画坐标轴标签走 newlib 浮点 printf（吃栈极凶），
    // 默认 7168 栈会在图表渲染时溢出（Stack protection fault），由描述表指定。
    port_cfg.task_stack = pd->task_stack;
    if (lvgl_port_init(&port_cfg) != ESP_OK) {
        ESP_LOGE(TAG, "❌ lvgl_port_init 失败");
        return ESP_FAIL;
    }

    // 接入 MIPI DSI 显示（参数全部来自面板描述）
    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io,
        .panel_handle = panel,
        .control_handle = control_panel,
        .buffer_size = pd->buffer_px,
        .double_buffer = pd->double_buffer,
        .hres = pd->h_res,
        .vres = pd->v_res,
        .monochrome = false,
        .color_format = pd->color_format,
        .rotation = { .swap_xy = false, .mirror_x = false, .mirror_y = false },
        .flags = {
            .buff_dma = pd->buff_dma,
            .buff_spiram = pd->buff_spiram,
            .sw_rotate = pd->sw_rotate,
            .direct_mode = pd->direct_mode,
        },
    };
    const lvgl_port_display_dsi_cfg_t dpi_cfg = {
        .flags = { .avoid_tearing = pd->avoid_tearing },
    };
    lv_display_t *disp = lvgl_port_add_disp_dsi(&disp_cfg, &dpi_cfg);
    if (disp == NULL) {
        ESP_LOGE(TAG, "❌ lvgl_port_add_disp_dsi 失败");
        return ESP_FAIL;
    }

    // ⚠️ 所有 LVGL API 必须在 lvgl_port 锁内调用，否则与渲染任务竞态，命中
    //    lv_inv_area 的 rendering_in_progress 断言导致死锁（白屏/看门狗）。
    if (lvgl_port_lock(0)) {
        lv_display_set_rotation(disp, pd->init_rotation);
        lvgl_port_unlock();
    }
    ESP_LOGI(TAG, "🖥️ LVGL 逻辑分辨率 %lux%lu",
             (unsigned long)lv_display_get_horizontal_resolution(disp),
             (unsigned long)lv_display_get_vertical_resolution(disp));

    // 触摸（非致命，各屏自带实现）
    if (pd->touch_attach) {
        pd->touch_attach(disp, tp_pins, pd->h_res, pd->v_res);
    }

    // 加载 widgets demo（LVGL API 调用需加锁）
    if (lvgl_port_lock(0)) {
        lv_demo_widgets();
        lvgl_port_unlock();
        ESP_LOGI(TAG, "✅ lv_demo_widgets 已加载");
    } else {
        ESP_LOGE(TAG, "❌ lvgl_port_lock 失败");
        return ESP_FAIL;
    }

    return ESP_OK;
}
