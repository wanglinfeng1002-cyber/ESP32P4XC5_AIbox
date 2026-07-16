// -*- coding: utf-8 -*-
// 通用 LVGL 接入层：所有屏相关差异从 lcd_panel_desc_t 读取，本文件无面板相关 #if。
// 触摸实现由各屏自带（desc->touch_attach），本文件不关心具体触摸型号。
// 唯一的编译期开关是 LVGL_DEMO_BENCHMARK（与面板无关，见 lvgl_demo.h）。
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

    // ⚠️ 不要在这里调 lv_init()：esp_lvgl_port 会在自己的 taskLVGL 里调用它，
    //    并用任务通知阻塞 lvgl_port_init() 直到初始化完成（超时 5s）。这里抢先调
    //    只会让 port 里那次变成空操作并打印 "lv_init: already initialized" 警告，
    //    还把 LVGL 的初始化上下文挪到了 app_main 任务。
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

    // 打印本次跑分对应的缓冲配置：跑分数据必须能对应到具体配置才有意义
    ESP_LOGI(TAG,
             "📊 基准配置 | 缓冲 %lu px ×%d | %s | dma=%d spiram=%d | direct=%d 避撕裂=%d | 旋转 %d° sw_rotate=%d PPA=%s",
             (unsigned long)pd->buffer_px, pd->double_buffer ? 2 : 1,
             pd->color_format == LV_COLOR_FORMAT_RGB888 ? "RGB888" : "RGB565",
             pd->buff_dma, pd->buff_spiram, pd->direct_mode, pd->avoid_tearing,
             pd->init_rotation * 90, pd->sw_rotate,
#if CONFIG_LVGL_PORT_ENABLE_PPA
             pd->sw_rotate && pd->init_rotation != LV_DISPLAY_ROTATION_0 ? "硬件旋转" : "已启用但本屏不旋转"
#else
             "未启用(CPU 软旋转)"
#endif
            );

    // 加载 demo（LVGL API 调用需加锁）
    if (lvgl_port_lock(0)) {
#if LVGL_DEMO_BENCHMARK
        lv_demo_benchmark();
#else
        lv_demo_widgets();
#endif
        lvgl_port_unlock();
        ESP_LOGI(TAG, "✅ %s 已加载", LVGL_DEMO_BENCHMARK ? "lv_demo_benchmark" : "lv_demo_widgets");
    } else {
        ESP_LOGE(TAG, "❌ lvgl_port_lock 失败");
        return ESP_FAIL;
    }

    return ESP_OK;
}
