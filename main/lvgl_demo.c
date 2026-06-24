// -*- coding: utf-8 -*-
// LVGL(9.x) + esp_lvgl_port 接入 ST7703 MIPI 屏 + GT911 触摸，显示 lv_demo_widgets。

#include "lvgl_demo.h"

#include "driver/i2c_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"
#include "demos/lv_demos.h"

#include "st7703_lcd.h"

static const char *TAG = "lvgl_demo";

// ====== GT911 触摸引脚（新原理图）======
#define TP_I2C_PORT  I2C_NUM_0
#define TP_PIN_SDA   GPIO_NUM_28   // TP_SDA
#define TP_PIN_SCL   GPIO_NUM_29   // TP_SCL
#define TP_PIN_INT   GPIO_NUM_27   // TP_INT
#define TP_PIN_RST   GPIO_NUM_NC   // 新原理图无 TP_RST
#define TP_I2C_HZ    400000

// 初始化 GT911，成功返回触摸句柄，失败返回 NULL（不致命）。
static esp_lcd_touch_handle_t touch_init(void)
{
    i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = TP_I2C_PORT,
        .sda_io_num = TP_PIN_SDA,
        .scl_io_num = TP_PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags = { .enable_internal_pullup = 1 },
    };
    i2c_master_bus_handle_t bus = NULL;
    if (i2c_new_master_bus(&i2c_cfg, &bus) != ESP_OK) {
        ESP_LOGW(TAG, "触摸 I2C 总线创建失败");
        return NULL;
    }

    esp_lcd_panel_io_handle_t tp_io = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_cfg = {
        .dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS,
        .control_phase_bytes = 1,
        .dc_bit_offset = 0,
        .lcd_cmd_bits = 16,
        .lcd_param_bits = 0,
        .flags = { .disable_control_phase = 1 },
        .scl_speed_hz = TP_I2C_HZ,
    };
    if (esp_lcd_new_panel_io_i2c(bus, &tp_io_cfg, &tp_io) != ESP_OK) {
        ESP_LOGW(TAG, "触摸 I2C panel IO 创建失败");
        return NULL;
    }

    esp_lcd_touch_config_t tcfg = {
        .x_max = ST7703_LCD_H_RES,
        .y_max = ST7703_LCD_V_RES,
        .rst_gpio_num = TP_PIN_RST,
        .int_gpio_num = TP_PIN_INT,
        .levels = { .reset = 0, .interrupt = 0 },
        .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },
    };
    esp_lcd_touch_handle_t touch = NULL;
    if (esp_lcd_touch_new_i2c_gt911(tp_io, &tcfg, &touch) != ESP_OK) {
        ESP_LOGW(TAG, "GT911 初始化失败（检查 TP_SCL=29/TP_SDA=28/TP_INT=27 及地址）");
        return NULL;
    }
    ESP_LOGI(TAG, "GT911 触摸初始化成功");
    return touch;
}

esp_err_t lvgl_demo_start(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t io)
{
    ESP_LOGI(TAG, "初始化 LVGL 库");
    lv_init();

    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    if (lvgl_port_init(&port_cfg) != ESP_OK) {
        ESP_LOGE(TAG, "lvgl_port_init 失败");
        return ESP_FAIL;
    }

    // 接入 MIPI DSI 显示
    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io,
        .panel_handle = panel,
        .control_handle = NULL,
        .buffer_size = (uint32_t)(ST7703_LCD_H_RES * 50),
        .double_buffer = false,
        .hres = ST7703_LCD_H_RES,
        .vres = ST7703_LCD_V_RES,
        .monochrome = false,
        .rotation = { .swap_xy = false, .mirror_x = false, .mirror_y = false },
        .flags = { .buff_dma = true, .buff_spiram = false, .sw_rotate = true },
    };
    const lvgl_port_display_dsi_cfg_t dpi_cfg = {
        .flags = { .avoid_tearing = false },
    };
    lv_display_t *disp = lvgl_port_add_disp_dsi(&disp_cfg, &dpi_cfg);
    if (disp == NULL) {
        ESP_LOGE(TAG, "lvgl_port_add_disp_dsi 失败");
        return ESP_FAIL;
    }

    // 触摸（非致命）
    esp_lcd_touch_handle_t touch = touch_init();
    if (touch) {
        const lvgl_port_touch_cfg_t touch_cfg = {
            .disp = disp,
            .handle = touch,
        };
        if (lvgl_port_add_touch(&touch_cfg) == NULL) {
            ESP_LOGW(TAG, "触摸注册到 LVGL 失败");
        } else {
            ESP_LOGI(TAG, "触摸已注册到 LVGL");
        }
    }

    // 加载 widgets demo（LVGL API 调用需加锁）
    if (lvgl_port_lock(0)) {
        lv_demo_widgets();
        lvgl_port_unlock();
        ESP_LOGI(TAG, "lv_demo_widgets 已加载");
    } else {
        ESP_LOGE(TAG, "lvgl_port_lock 失败");
        return ESP_FAIL;
    }

    return ESP_OK;
}
