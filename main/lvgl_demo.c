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
#include "piano_audio.h"
#include "rotate_key.h"
#include "ui_piano.h"
#include "ui_strip.h"

static const char *TAG = "lvgl";

#if !LVGL_DEMO_BENCHMARK && LVGL_APP_PIANO
// 把 UI 的音符事件转给发声引擎（只往队列丢消息，不阻塞；
// 单点回退时在 LVGL 任务里跑，多点直连时在触摸事件任务里跑，两者都安全）
static void piano_note_cb(int midi_note, bool on)
{
    if (on) {
        piano_audio_note_on(midi_note);
    } else {
        piano_audio_note_off(midi_note);
    }
}

// 触摸事件任务上下文：物理坐标 → LVGL 逻辑坐标（与 indev 用同一个旋转函数，
// 只读显示的 rotation/分辨率，任意任务可调），再交给钢琴做几何命中。
static void piano_touch_listener(const lcd_touch_point_t *points, int count,
                                 void *user_data)
{
    lv_display_t *disp = user_data;
    ui_piano_touch_t upts[10];
    if (count > (int)(sizeof(upts) / sizeof(upts[0]))) {
        count = sizeof(upts) / sizeof(upts[0]);
    }
    for (int i = 0; i < count; ++i) {
        lv_point_t p = { .x = points[i].x, .y = points[i].y };
        lv_display_rotate_point(disp, &p);
        upts[i].x = (int16_t)p.x;
        upts[i].y = (int16_t)p.y;
        upts[i].id = points[i].id;
    }
    ui_piano_touch_update(upts, count);
}
#endif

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

    // 加载界面（LVGL API 调用需加锁）
    if (lvgl_port_lock(0)) {
#if LVGL_DEMO_BENCHMARK
        lv_demo_benchmark();
        const char *app_name = "lv_demo_benchmark";
#elif LVGL_APP_PIANO
        ui_piano_create(NULL);
        // 发声非致命：ES8389 初始化失败只是没声音，键盘照常可用
        if (piano_audio_init() == ESP_OK) {
            ui_piano_set_note_cb(piano_note_cb);
        } else {
            ESP_LOGW(TAG, "⚠️ 钢琴发声初始化失败，仅显示键盘（无声）");
        }
        const char *app_name = "桌面钢琴 UI";
#elif LVGL_APP_STRIP
        ui_strip_create(NULL);
        const char *app_name = "条形屏展示界面";
#else
        // ⚠️ lv_demo_widgets 按 LV_HOR_RES 选布局（lv_demo_widgets_components.c）：
        //      <=320 SMALL / <720 MEDIUM / 否则 LARGE
        //    720 宽正好落进 LARGE，而 LARGE 是给宽屏设计的——tab bar 直接
        //    pad_left = LV_HOR_RES/2（左半屏让给 logo），profile 页用双列 grid。
        //    放到 720x720 方屏或 720x1280 竖屏上宽度不够，两侧内容被裁掉。
        //    这里在建 UI 期间把宽度临时报成 719 让它选 MEDIUM，建完立刻改回；
        //    demo 内部用 flex/grid 相对布局，恢复真实宽度后会自动重排填满屏幕。
        const int32_t real_w = lv_display_get_horizontal_resolution(disp);
        const int32_t real_h = lv_display_get_vertical_resolution(disp);
        const bool narrow_for_large = (real_w >= 720 && real_w < 800) || real_w <= real_h;
        if (narrow_for_large) {
            lv_display_set_resolution(disp, 719, real_h);
        }
        lv_demo_widgets();
        if (narrow_for_large) {
            lv_display_set_resolution(disp, real_w, real_h);
            ESP_LOGI(TAG, "📐 %ldx%ld 非宽屏：已让 widgets 走 MEDIUM 布局，避免两侧裁切",
                     (long)real_w, (long)real_h);
        }
        const char *app_name = "lv_demo_widgets";
#endif
        lvgl_port_unlock();
        ESP_LOGI(TAG, "✅ %s 已加载", app_name);
    } else {
        ESP_LOGE(TAG, "❌ lvgl_port_lock 失败");
        return ESP_FAIL;
    }

    // BOOT 键横竖屏切换（非致命：失败只是没有按键切换，显示照常）
    if (rotate_key_start(disp, pd->h_res, pd->v_res) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ BOOT 键横竖屏切换未启用");
    }

#if !LVGL_DEMO_BENCHMARK && LVGL_APP_PIANO
    // 面板支持原始多点上报时切到直连模式（和弦/多指刮奏）。
    // 顺序：先注册监听（直连未启用前 ui_piano_touch_update 直接忽略，安全），
    // 注册成功再启用直连；失败则保持 LVGL indev 单点路径。
    if (pd->touch_listen) {
        if (pd->touch_listen(piano_touch_listener, disp) == ESP_OK) {
            if (lvgl_port_lock(0)) {
                ui_piano_enable_direct_touch();
                lvgl_port_unlock();
            }
            ESP_LOGI(TAG, "✅ 钢琴已切多点直连（和弦可用，绕过 LVGL 单指针 indev）");
        } else {
            ESP_LOGW(TAG, "⚠️ 多点直连注册失败，钢琴保持 LVGL 单点触摸");
        }
    }
#endif

    return ESP_OK;
}
