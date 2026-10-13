// -*- coding: utf-8 -*-
// ESP32-P4 MIPI-DSI 屏幕 + LVGL widgets demo（面板描述表驱动）。
// 换屏只需改 lcd_panel_select.h 的 LCD_PANEL_ACTIVE；加新屏见 lcd_panel.h 说明。

#include "driver/gpio.h"
#include "esp_lcd_types.h"
#include "esp_log.h"

#include "lcd_panel.h"
#include "lcd_panel_select.h"
#include "lvgl_demo.h"
#include "touch_raw_test.h"
#include "sd_video_player.h"

static const char *TAG = "p4_lcd";

// ====== 🧪 纯驱动多点触摸验证开关 ======
// 1 = 不建 DSI 总线、不初始化面板、不启动 LVGL，只跑触摸驱动并逐帧逐点打印。
//     用于把「DSI 面板工作时对触摸的电气干扰」这个变量单独分离出来。
// 0 = 正常启动显示 + LVGL 应用
#ifndef APP_TOUCH_RAW_TEST
#define APP_TOUCH_RAW_TEST  0
#endif

// ============================================================
// 🔌 屏幕 + 触摸全部 6 个 IO 统一在这里配置（依据 AIbox 新原理图）
//    各屏共用同一组引脚。
// ============================================================
#define PIN_LCD_RST   GPIO_NUM_26   // LCD 与触摸共用复位
#define PIN_LCD_BL    GPIO_NUM_30   // LCD 背光（高=亮）
#define PIN_TP_SDA    GPIO_NUM_28   // 触摸 I2C SDA
#define PIN_TP_SCL    GPIO_NUM_29   // 触摸 I2C SCL
#define PIN_TP_INT    GPIO_NUM_27   // 触摸中断
#define PIN_TP_RST    PIN_LCD_RST   // 触摸复位与 LCD 共用 GPIO26

void app_main(void)
{
    const lcd_panel_desc_t *pd = &LCD_PANEL_ACTIVE;
    ESP_LOGI(TAG, "🚀 ESP32-P4 %s MIPI LCD 启动（SD 卡视频优先）", pd->name);

    const lcd_touch_pins_t tp_pins = {
        .sda = PIN_TP_SDA,
        .scl = PIN_TP_SCL,
        .irq = PIN_TP_INT,
        .rst = PIN_TP_RST,
    };

#if APP_TOUCH_RAW_TEST
    // 纯驱动验证：整个显示链路都不碰，函数内常驻循环不返回
    touch_raw_test_run(PIN_LCD_RST, PIN_LCD_BL, &tp_pins);
    return;
#endif

    // 1. 面板上电 + 初始化；GPIO26 会同时复位 LCD 与触摸控制器
    esp_lcd_panel_handle_t panel = NULL, control_panel = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    if (pd->lcd_init(PIN_LCD_RST, PIN_LCD_BL, &tp_pins,
                     &panel, &control_panel, &io) != ESP_OK) {
        ESP_LOGE(TAG, "❌ 屏幕初始化失败");
        return;
    }

    // 视频独占 DPI 缓冲；成功时常驻播放，不创建 LVGL 或触摸输入设备。
    const esp_err_t video_ret = sd_video_play_if_available(pd, panel);
    if (video_ret != ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "SD 卡视频未能持续播放：%s，回退 LVGL", esp_err_to_name(video_ret));
    }

    // 2. 面板流程未提前创建触摸时，在 LVGL 启动前执行兜底创建
    if (pd->touch_prepare) {
        const esp_err_t touch_ret = pd->touch_prepare(&tp_pins, pd->h_res, pd->v_res);
        if (touch_ret != ESP_OK) {
            ESP_LOGW(TAG, "⚠️ LCD 初始化后触摸创建失败：%s，继续启动显示",
                     esp_err_to_name(touch_ret));
        }
    }

    // 3. 启动 LVGL，并把已创建的触摸设备挂到输入设备
    if (lvgl_start(pd, panel, control_panel, io, &tp_pins) != ESP_OK) {
        ESP_LOGE(TAG, "❌ LVGL 启动失败");
        return;
    }

    ESP_LOGI(TAG, "✅ %s + LVGL widgets demo 已启动（%lux%lu）",
             pd->name, (unsigned long)pd->h_res, (unsigned long)pd->v_res);
}
