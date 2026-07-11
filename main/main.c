// -*- coding: utf-8 -*-
// ESP32-P4 MIPI-DSI 屏幕 + LVGL widgets demo（面板描述表驱动）。
// 换屏只需改 lcd_panel_select.h 的 LCD_PANEL_ACTIVE；加新屏见 lcd_panel.h 说明。

#include "driver/gpio.h"
#include "esp_lcd_types.h"
#include "esp_log.h"

#include "lcd_panel.h"
#include "lcd_panel_select.h"
#include "lvgl_demo.h"

static const char *TAG = "p4_lcd";

// ============================================================
// 🔌 屏幕 + 触摸全部 6 个 IO 统一在这里配置（依据 AIbox 新原理图）
//    两种屏（4 寸 ST7703 / 6.2 寸 AXS15260）共用同一组引脚。
// ============================================================
#define PIN_LCD_RST   GPIO_NUM_26   // LCD 复位
#define PIN_LCD_BL    GPIO_NUM_30   // LCD 背光（高=亮）
#define PIN_TP_SDA    GPIO_NUM_28   // 触摸 I2C SDA
#define PIN_TP_SCL    GPIO_NUM_29   // 触摸 I2C SCL
#define PIN_TP_INT    GPIO_NUM_27   // 触摸中断
#define PIN_TP_RST    GPIO_NUM_NC   // 触摸复位（新原理图未接）

void app_main(void)
{
    const lcd_panel_desc_t *pd = &LCD_PANEL_ACTIVE;
    ESP_LOGI(TAG, "🚀 ESP32-P4 %s MIPI LCD + LVGL 启动", pd->name);

    // 1. 面板上电 + 初始化（RST/BL 引脚在此传入）
    esp_lcd_panel_handle_t panel = NULL, control_panel = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    if (pd->lcd_init(PIN_LCD_RST, PIN_LCD_BL, &panel, &control_panel, &io) != ESP_OK) {
        ESP_LOGE(TAG, "❌ 屏幕初始化失败");
        return;
    }

    // 2. 启动 LVGL（含触摸，触摸引脚在此传入）
    const lcd_touch_pins_t tp_pins = {
        .sda = PIN_TP_SDA,
        .scl = PIN_TP_SCL,
        .irq = PIN_TP_INT,
        .rst = PIN_TP_RST,
    };
    if (lvgl_start(pd, panel, control_panel, io, &tp_pins) != ESP_OK) {
        ESP_LOGE(TAG, "❌ LVGL 启动失败");
        return;
    }

    ESP_LOGI(TAG, "✅ %s + LVGL widgets demo 已启动（%lux%lu）",
             pd->name, (unsigned long)pd->h_res, (unsigned long)pd->v_res);
}
