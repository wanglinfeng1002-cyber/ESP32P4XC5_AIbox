// -*- coding: utf-8 -*-
// ESP32-P4 + ST7703 720x720 MIPI-DSI 屏幕 + LVGL widgets demo（含 GT911 触摸）

#include "esp_lcd_types.h"
#include "esp_log.h"

#include "lvgl_demo.h"
#include "st7703_lcd.h"

static const char *TAG = "p4_lcd";

void app_main(void)
{
    ESP_LOGI(TAG, "ESP32-P4 ST7703 MIPI LCD + LVGL 启动");

    esp_lcd_panel_handle_t panel = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    if (st7703_lcd_init(&panel, &io) != ESP_OK) {
        ESP_LOGE(TAG, "ST7703 屏幕初始化失败");
        return;
    }

    if (lvgl_demo_start(panel, io) != ESP_OK) {
        ESP_LOGE(TAG, "LVGL demo 启动失败");
        return;
    }

    ESP_LOGI(TAG, "屏幕 + LVGL widgets demo 已启动");
}
