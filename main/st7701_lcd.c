// -*- coding: utf-8 -*-
// ST7701 480x480 圆屏初始化参数移植自本仓库已验证的 xiaozhi 板级实现。

#include "st7701_lcd.h"

#include "config.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdint.h>

static const char *TAG = "st7701_lcd";
static esp_ldo_channel_handle_t s_phy_ldo = NULL;

typedef struct {
    int cmd;
    const void *data;
    size_t data_bytes;
    unsigned int delay_ms;
} st7701_init_cmd_t;

// 厂家提供的 ST7701 2.76/2.8 寸 MIPI 初始化命令序列。
static const st7701_init_cmd_t s_lcd_init_cmds[] = {
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x13}, 5, 0},
    {0xEF, (uint8_t[]){0x08}, 1, 0},
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x10}, 5, 0},
    {0xC0, (uint8_t[]){0x3B, 0x00}, 2, 0},
    {0xC1, (uint8_t[]){0x10, 0x0C}, 2, 0},
    {0xC2, (uint8_t[]){0x07, 0x0A}, 2, 0},
    // 清除 SS 位，直接修正水平方向，避免人像左右镜像。
    {0xC7, (uint8_t[]){0x00}, 1, 0},
    {0xCC, (uint8_t[]){0x10}, 1, 0},
    {0xB0, (uint8_t[]){0x05, 0x12, 0x98, 0x0E, 0x0F, 0x07, 0x07, 0x09,
                       0x09, 0x23, 0x05, 0x52, 0x0F, 0x67, 0x2C, 0x11}, 16, 0},
    {0xB1, (uint8_t[]){0x0B, 0x11, 0x97, 0x0C, 0x12, 0x06, 0x06, 0x08,
                       0x08, 0x22, 0x03, 0x51, 0x11, 0x66, 0x2B, 0x0F}, 16, 0},
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x11}, 5, 0},
    {0xB0, (uint8_t[]){0x5D}, 1, 0},
    {0xB1, (uint8_t[]){0x2D}, 1, 0},
    {0xB2, (uint8_t[]){0x81}, 1, 0},
    {0xB3, (uint8_t[]){0x80}, 1, 0},
    {0xB5, (uint8_t[]){0x4E}, 1, 0},
    {0xB7, (uint8_t[]){0x85}, 1, 0},
    {0xB8, (uint8_t[]){0x20}, 1, 0},
    {0xC1, (uint8_t[]){0x78}, 1, 0},
    {0xC2, (uint8_t[]){0x78}, 1, 0},
    {0xD0, (uint8_t[]){0x88}, 1, 0},
    {0xE0, (uint8_t[]){0x00, 0x00, 0x02}, 3, 0},
    {0xE1, (uint8_t[]){0x06, 0x30, 0x08, 0x30, 0x05, 0x30, 0x07, 0x30,
                       0x00, 0x33, 0x33}, 11, 0},
    {0xE2, (uint8_t[]){0x11, 0x11, 0x33, 0x33, 0xF4, 0x00, 0x00, 0x00,
                       0xF4, 0x00, 0x00, 0x00}, 12, 0},
    {0xE3, (uint8_t[]){0x00, 0x00, 0x11, 0x11}, 4, 0},
    {0xE4, (uint8_t[]){0x44, 0x44}, 2, 0},
    {0xE5, (uint8_t[]){0x0D, 0xF5, 0x30, 0xF0, 0x0F, 0xF7, 0x30, 0xF0,
                       0x09, 0xF1, 0x30, 0xF0, 0x0B, 0xF3, 0x30, 0xF0}, 16, 0},
    {0xE6, (uint8_t[]){0x00, 0x00, 0x11, 0x11}, 4, 0},
    {0xE7, (uint8_t[]){0x44, 0x44}, 2, 0},
    {0xE8, (uint8_t[]){0x0C, 0xF4, 0x30, 0xF0, 0x0E, 0xF6, 0x30, 0xF0,
                       0x08, 0xF0, 0x30, 0xF0, 0x0A, 0xF2, 0x30, 0xF0}, 16, 0},
    {0xE9, (uint8_t[]){0x36, 0x01}, 2, 0},
    {0xEB, (uint8_t[]){0x00, 0x01, 0xE4, 0xE4, 0x44, 0x88, 0x40}, 7, 0},
    {0xED, (uint8_t[]){0xFF, 0x10, 0xAF, 0x76, 0x54, 0x2B, 0xCF, 0xFF,
                       0xFF, 0xFC, 0xB2, 0x45, 0x67, 0xFA, 0x01, 0xFF}, 16, 0},
    {0xEF, (uint8_t[]){0x08, 0x08, 0x08, 0x45, 0x3F, 0x54}, 6, 0},
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x00}, 5, 0},
    {0x11, NULL, 0, 120},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
    {0x36, (uint8_t[]){0x00}, 1, 0},
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x29, NULL, 0, 20},
};

void st7701_lcd_set_backlight(bool on)
{
    gpio_set_level(DISPLAY_BACKLIGHT_PIN,
                   on ^ DISPLAY_BACKLIGHT_OUTPUT_INVERT);
}

static esp_err_t st7701_hardware_reset(void)
{
    gpio_config_t reset_config = {
        .pin_bit_mask = 1ULL << PIN_NUM_LCD_RST,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&reset_config), TAG, "配置 ST7701 复位引脚失败");
    ESP_RETURN_ON_ERROR(gpio_set_level(PIN_NUM_LCD_RST, 0), TAG, "拉低 ST7701 复位引脚失败");
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_RETURN_ON_ERROR(gpio_set_level(PIN_NUM_LCD_RST, 1), TAG, "释放 ST7701 复位引脚失败");
    vTaskDelay(pdMS_TO_TICKS(10));
    return ESP_OK;
}

static esp_err_t st7701_send_init_commands(esp_lcd_panel_io_handle_t panel_io)
{
    for (size_t i = 0; i < sizeof(s_lcd_init_cmds) / sizeof(s_lcd_init_cmds[0]); ++i) {
        const st7701_init_cmd_t *init_cmd = &s_lcd_init_cmds[i];
        ESP_RETURN_ON_ERROR(
            esp_lcd_panel_io_tx_param(panel_io, init_cmd->cmd, init_cmd->data, init_cmd->data_bytes),
            TAG, "下发 ST7701 初始化命令 0x%02X 失败", init_cmd->cmd);
        if (init_cmd->delay_ms > 0) {
            vTaskDelay(pdMS_TO_TICKS(init_cmd->delay_ms));
        }
    }
    return ESP_OK;
}

esp_err_t st7701_lcd_init(esp_lcd_panel_handle_t *out_panel, esp_lcd_panel_io_handle_t *out_io)
{
    ESP_RETURN_ON_FALSE(out_panel != NULL, ESP_ERR_INVALID_ARG, TAG, "显示输出句柄为空");

    gpio_config_t backlight_config = {
        .pin_bit_mask = 1ULL << DISPLAY_BACKLIGHT_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&backlight_config), TAG, "配置背光引脚失败");
    st7701_lcd_set_backlight(false);

    esp_ldo_channel_config_t ldo_config = {
        .chan_id = DISPLAY_MIPI_DSI_PHY_LDO_CHAN,
        .voltage_mv = DISPLAY_MIPI_DSI_PHY_LDO_VOLTAGE_MV,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_config, &s_phy_ldo),
                        TAG, "申请 MIPI DSI PHY LDO 失败");
    ESP_LOGI(TAG, "MIPI DSI PHY 电源已启用：LDO通道=%d 电压=%dmV",
             DISPLAY_MIPI_DSI_PHY_LDO_CHAN, DISPLAY_MIPI_DSI_PHY_LDO_VOLTAGE_MV);

    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = DISPLAY_MIPI_DSI_LANE_NUM,
        .phy_clk_src = MIPI_DSI_PHY_CLK_SRC_DEFAULT,
        .lane_bit_rate_mbps = DISPLAY_MIPI_DSI_LANE_RATE_MBPS,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus),
                        TAG, "创建 MIPI DSI 总线失败");

    esp_lcd_panel_io_handle_t panel_io = NULL;
    esp_lcd_dbi_io_config_t dbi_config = {
        .virtual_channel = 0,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &panel_io),
                        TAG, "创建 ST7701 DBI IO 失败");

    esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = DISPLAY_DPI_CLK_FREQ_MHZ,
        .pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565,
        .num_fbs = 2,
        .video_timing = {
            .h_size = ST7701_LCD_H_RES,
            .v_size = ST7701_LCD_V_RES,
            .hsync_back_porch = 40,
            .hsync_pulse_width = 20,
            .hsync_front_porch = 40,
            .vsync_back_porch = 30,
            .vsync_pulse_width = 20,
            .vsync_front_porch = 30,
        },
        .flags = { .use_dma2d = true },
    };

    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_dpi(dsi_bus, &dpi_config, &panel),
                        TAG, "创建 MIPI DPI 面板失败");
    ESP_RETURN_ON_ERROR(st7701_hardware_reset(), TAG, "硬件复位 ST7701 失败");

    // 部分 v1.3 板卡不支持 DSI 读返回，通用驱动读取 0x04 会永久阻塞；这里只执行写命令。
    ESP_RETURN_ON_ERROR(st7701_send_init_commands(panel_io),
                        TAG, "下发 ST7701 初始化序列失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "初始化 MIPI DPI 面板失败");

    st7701_lcd_set_backlight(true);
    *out_panel = panel;
    if (out_io != NULL) {
        *out_io = panel_io;
    }
    ESP_LOGI(TAG, "ST7701 2.76寸圆屏初始化完成：%dx%d RGB565 2Lane %dMbps，双 framebuffer",
             ST7701_LCD_H_RES, ST7701_LCD_V_RES, DISPLAY_MIPI_DSI_LANE_RATE_MBPS);
    return ESP_OK;
}
