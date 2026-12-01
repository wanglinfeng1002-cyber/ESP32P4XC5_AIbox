// -*- coding: utf-8 -*-
// ESP32-P4 MIPI-DSI 屏幕 + LVGL widgets demo（面板描述表驱动）。
// 换屏只需改 lcd_panel_select.h 的 LCD_PANEL_ACTIVE；加新屏见 lcd_panel.h 说明。

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_lcd_types.h"
#include "esp_log.h"

#include "lcd_panel.h"
#include "lcd_panel_select.h"
#include "lvgl_demo.h"
#include "sd_video_player.h"

static const char *TAG = "p4_lcd";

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

static bool dock_backlight_ready;
static const uint32_t dock_backlight_max_duty = (1U << LEDC_TIMER_10_BIT) - 1;

static esp_err_t dock_backlight_init(void)
{
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 1000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t channel = {
        .gpio_num = PIN_LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = dock_backlight_max_duty,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "GX610 背光 PWM 定时器初始化失败");
    // GX610 初始化先用 GPIO30 点亮屏幕。交给 LEDC 前释放普通 GPIO 输出。
    ESP_RETURN_ON_ERROR(gpio_reset_pin(PIN_LCD_BL), TAG, "GX610 背光 GPIO 释放失败");
    const esp_err_t ret = ledc_channel_config(&channel);
    if (ret != ESP_OK) {
        const gpio_config_t gpio = {
            .pin_bit_mask = 1ULL << PIN_LCD_BL,
            .mode = GPIO_MODE_OUTPUT,
        };
        gpio_set_level(PIN_LCD_BL, 1);
        const esp_err_t restore = gpio_config(&gpio);
        ESP_LOGE(TAG, "GX610 背光 PWM 接管失败：%s，恢复 GPIO 常亮：%s",
                 esp_err_to_name(ret), esp_err_to_name(restore));
        return ret;
    }
    ESP_LOGI(TAG, "GX610 板载背光 PWM 已就绪（GPIO%d，1000 Hz）", PIN_LCD_BL);
    return ESP_OK;
}

static bool dock_set_backlight(uint8_t percent)
{
    if (!dock_backlight_ready) {
        return false;
    }
    // 调光只在 LVGL 任务中执行。ESP-IDF 6.1 的组合接口依赖 fade 服务。
    const uint32_t duty = (percent * dock_backlight_max_duty + 50) / 100;
    esp_err_t ret = ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    if (ret == ESP_OK) {
        ret = ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "GX610 背光调到 %u%% 失败：%s", (unsigned)percent, esp_err_to_name(ret));
    }
    return ret == ESP_OK;
}

void app_main(void)
{
    const lcd_panel_desc_t *pd = &LCD_PANEL_ACTIVE;
    const bool use_dock = pd == &lcd_panel_gx610_12in;
    ESP_LOGI(TAG, "🚀 ESP32-P4 %s MIPI LCD 启动（%s）", pd->name,
             use_dock ? "触摸 Dock" : "SD 卡视频优先");

    const lcd_touch_pins_t tp_pins = {
        .sda = PIN_TP_SDA,
        .scl = PIN_TP_SCL,
        .irq = PIN_TP_INT,
        .rst = PIN_TP_RST,
    };

    // 1. 面板上电 + 初始化；GPIO26 会同时复位 LCD 与触摸控制器
    esp_lcd_panel_handle_t panel = NULL, control_panel = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    if (pd->lcd_init(PIN_LCD_RST, PIN_LCD_BL, &tp_pins,
                     &panel, &control_panel, &io) != ESP_OK) {
        ESP_LOGE(TAG, "❌ 屏幕初始化失败");
        return;
    }

    // 视频独占 DPI 缓冲；成功时常驻播放，不创建 LVGL 或触摸输入设备。
    if (use_dock) {
        dock_backlight_ready = dock_backlight_init() == ESP_OK;
    } else {
        const esp_err_t video_ret = sd_video_play_if_available(pd, panel);
        if (video_ret != ESP_ERR_NOT_FOUND) {
            ESP_LOGW(TAG, "SD 卡视频未能持续播放：%s，回退 LVGL", esp_err_to_name(video_ret));
        }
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
    if (lvgl_start(pd, panel, control_panel, io, &tp_pins,
                   use_dock ? dock_set_backlight : NULL) != ESP_OK) {
        ESP_LOGE(TAG, "❌ LVGL 启动失败");
        return;
    }

    ESP_LOGI(TAG, "✅ %s + LVGL %s 已启动（%lux%lu）",
             pd->name, use_dock ? "Dock" : "widgets demo",
             (unsigned long)pd->h_res, (unsigned long)pd->v_res);
}
