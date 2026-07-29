// -*- coding: utf-8 -*-
// 纯驱动多点触摸验证：不建 DSI 总线、不初始化面板、不启动 LVGL，只跑触摸驱动。
//
// 目的不是"排除 LVGL 转发"——那一层的 📐 上报形态日志已经打在驱动解析处，
// 在任何应用代码介入之前。本测试真正分离的是 **DSI 面板工作时对触摸的电气干扰**：
// 条形屏窄长、触摸与显示共用 FPC，显示噪声耦合进感应层导致第二指检测不到，
// 是这类屏的常见现象。面板不上电时若能报双指，就说明问题在干扰而非 TP 固件。
//
// ⚠️ 共用复位必须自己打：TP_RST 与 LCD_RST 都是 GPIO26，生产路径里这个复位脉冲
//    由 gx610_lcd_init() 负责（触摸驱动 shared_reset=1 主动不碰复位脚）。
//    跳过面板初始化就等于跳过了 TP 复位，会直接卡在探测阶段——那是假阴性，不是结论。
//    所以这里逐字复刻 gx610_lcd_init() 的复位时序。

#include "touch_raw_test.h"

#include "driver/gpio.h"
#include "esp_lcd_touch_gx610.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "tp_raw";

#define TP_I2C_PORT       I2C_NUM_0
#define REPORT_PERIOD_MS  5000

void touch_raw_test_run(gpio_num_t shared_rst, gpio_num_t backlight,
                        const lcd_touch_pins_t *pins)
{
    ESP_LOGI(TAG, "════════ 纯驱动多点触摸验证（无 DSI / 无 LVGL）════════");

    // 背光关掉：面板未初始化，点亮只会是花屏，也避免背光电流引入额外噪声
    if (backlight >= 0) {
        const gpio_config_t bl_cfg = {
            .pin_bit_mask = 1ULL << backlight,
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        gpio_config(&bl_cfg);
        gpio_set_level(backlight, 0);
    }

    // 复刻 gx610_lcd_init() 的共用复位时序：低 10ms → 释放 → 等 10ms 待数字核启动
    const gpio_config_t rst_cfg = {
        .pin_bit_mask = 1ULL << shared_rst,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&rst_cfg);
    gpio_set_level(shared_rst, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(shared_rst, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_LOGI(TAG, "✅ 共用复位 GPIO%d 已脉冲（与生产路径同时序）", shared_rst);

    // 触摸配置与生产路径完全一致，保证结论可迁移
    gx610_touch_config_t cfg = {
        .i2c_sda = pins->sda,
        .i2c_scl = pins->scl,
        .rst_gpio = pins->rst,
        .int_gpio = pins->irq,
        .i2c_port = TP_I2C_PORT,
        .i2c_freq_hz = GX610_TOUCH_I2C_FREQ_HZ,
        .x_max = GX610_TOUCH_H_RES,
        .y_max = GX610_TOUCH_V_RES,
        .flags = {
            .swap_xy = 1,
            .mirror_x = 0,
            .mirror_y = 0,
            .shared_reset = 1,   // 复位已由上面手工完成，驱动不得再碰
        },
    };

    gx610_touch_handle_t touch = NULL;
    const esp_err_t ret = gx610_touch_new(&cfg, &touch);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "❌ 触摸创建失败：%s（复位时序或 I2C 接线问题，非多点结论）",
                 esp_err_to_name(ret));
        return;
    }

    gx610_touch_set_verbose(touch, true);
    ESP_LOGI(TAG, "════════════════════════════════════════════════");
    ESP_LOGI(TAG, "👉 请用两根手指同时按住屏幕不同位置，保持 2~3 秒");
    ESP_LOGI(TAG, "   看 🧪 行：Length=22/解析点数=2 → 控制器支持双指");
    ESP_LOGI(TAG, "             Length=18/解析点数=1 → TP 固件或屏体配置限制");
    ESP_LOGI(TAG, "════════════════════════════════════════════════");

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(REPORT_PERIOD_MS));
        ESP_LOGI(TAG, "📊 至今观测到的同帧最大触点数：%u",
                 gx610_touch_get_max_points_seen(touch));
    }
}
