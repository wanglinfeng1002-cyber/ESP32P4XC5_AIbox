// -*- coding: utf-8 -*-
// ST7701 480x480 圆屏初始化参数移植自本仓库 mipi_lcd 分支的已验证实现。

#include "st7701_lcd.h"

#include "sdkconfig.h"

#include "display_buffers.h"
#include "esp_idf_version.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "st7701_lcd";
static esp_ldo_channel_handle_t s_phy_ldo = NULL;

typedef struct {
    int cmd;
    const void *data;
    size_t data_bytes;
    unsigned int delay_ms;
} sila_st7701_init_cmd_t;

#if CONFIG_APP_PANEL_ST7701_2_1IN
// 厂家提供的 ST7701 2.1 寸 MIPI 初始化命令序列，移植自 mipi_lcd 分支 st7701_2_1in_lcd.c
// （sila-p4-2.1in-ball 板已点亮验证）；DSI/DPI 时序与 2.8 寸相同，仅面板调校不同。
static const sila_st7701_init_cmd_t s_lcd_init_cmds[] = {
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x13}, 5, 0},
    {0xEF, (uint8_t[]){0x08}, 1, 0},
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x10}, 5, 0},
    {0xC0, (uint8_t[]){0x3B, 0x00}, 2, 0},
    {0xC1, (uint8_t[]){0x0C, 0x02}, 2, 0},
    {0xC2, (uint8_t[]){0x30, 0x06}, 2, 0},
    {0xCC, (uint8_t[]){0x10}, 1, 0},
    {0xB0, (uint8_t[]){0x00, 0x0E, 0x56, 0x0D, 0x10, 0x05, 0x05, 0x07,
                       0x07, 0x22, 0x04, 0x13, 0x12, 0x6B, 0x73, 0xFF}, 16, 0},
    {0xB1, (uint8_t[]){0x00, 0x0E, 0x56, 0x0D, 0x10, 0x05, 0x05, 0x07,
                       0x07, 0x22, 0x04, 0x13, 0x12, 0x6B, 0x73, 0xFF}, 16, 0},
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x11}, 5, 0},
    {0xB0, (uint8_t[]){0x75}, 1, 0},
    {0xB1, (uint8_t[]){0x41}, 1, 0},
    {0xB2, (uint8_t[]){0x89}, 1, 0},
    {0xB3, (uint8_t[]){0x80}, 1, 0},
    {0xB5, (uint8_t[]){0x49}, 1, 0},
    {0xB7, (uint8_t[]){0x85}, 1, 0},
    {0xB8, (uint8_t[]){0x32}, 1, 0},
    {0xC1, (uint8_t[]){0x78}, 1, 0},
    {0xC2, (uint8_t[]){0x78}, 1, 0},
    {0xD0, (uint8_t[]){0x88}, 1, 0},
    {0xE0, (uint8_t[]){0x00, 0x00, 0x02}, 3, 100},
    {0xE1, (uint8_t[]){0x05, 0xC0, 0x07, 0xC0, 0x04, 0xC0, 0x06, 0xC0,
                       0x00, 0x44, 0x44}, 11, 0},
    {0xE2, (uint8_t[]){0x10, 0x10, 0x33, 0x33, 0xEC, 0xC0, 0x00, 0x00,
                       0xEC, 0xC0, 0x00, 0x00, 0x00}, 13, 0},
    {0xE3, (uint8_t[]){0x00, 0x00, 0x11, 0x11}, 4, 0},
    {0xE4, (uint8_t[]){0x44, 0x44}, 2, 0},
    {0xE5, (uint8_t[]){0x09, 0xF1, 0x10, 0xFA, 0x0B, 0xF3, 0x10, 0xFA,
                       0x05, 0xED, 0x10, 0xFA, 0x07, 0xEF, 0x10, 0xFA}, 16, 0},
    {0xE6, (uint8_t[]){0x00, 0x00, 0x11, 0x11}, 4, 0},
    {0xE7, (uint8_t[]){0x44, 0x44}, 2, 0},
    {0xE8, (uint8_t[]){0x08, 0xF0, 0x10, 0xFA, 0x0A, 0xF2, 0x10, 0xFA,
                       0x04, 0xEC, 0x10, 0xFA, 0x06, 0xEE, 0x10, 0xFA}, 16, 0},
    {0xEB, (uint8_t[]){0x02, 0x01, 0xE4, 0xE4, 0x44, 0x88, 0x00}, 7, 0},
    {0xED, (uint8_t[]){0xFF, 0x04, 0x56, 0x7F, 0xBA, 0x2F, 0xFF, 0xFF,
                       0xFF, 0xFF, 0xF2, 0xAB, 0xF7, 0x65, 0x40, 0xFF}, 16, 0},
    {0xEF, (uint8_t[]){0x10, 0x0D, 0x04, 0x08, 0x3F, 0x1F}, 6, 0},
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x00}, 5, 0},
    {0x11, NULL, 0, 120},
    {0x29, NULL, 0, 0},
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x36, (uint8_t[]){0x00}, 1, 0},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
};
#else
// 厂家提供的 ST7701 2.76/2.8 寸 MIPI 初始化命令序列。
static const sila_st7701_init_cmd_t s_lcd_init_cmds[] = {
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x13}, 5, 0},
    {0xEF, (uint8_t[]){0x08}, 1, 0},
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x10}, 5, 0},
    {0xC0, (uint8_t[]){0x3B, 0x00}, 2, 0},
    {0xC1, (uint8_t[]){0x10, 0x0C}, 2, 0},
    {0xC2, (uint8_t[]){0x07, 0x0A}, 2, 0},
    // 清除 SS 位，直接修正水平方向，避免后续面板镜像接口再次改写方向。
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
#endif

static esp_err_t sila_st7701_hardware_reset(void)
{
    gpio_config_t reset_config = {
        .pin_bit_mask = 1ULL << GPIO_NUM_26,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&reset_config), TAG, "配置 ST7701 复位引脚失败");
    ESP_RETURN_ON_ERROR(gpio_set_level(GPIO_NUM_26, 0), TAG, "拉低 ST7701 复位引脚失败");
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_RETURN_ON_ERROR(gpio_set_level(GPIO_NUM_26, 1), TAG, "释放 ST7701 复位引脚失败");
    vTaskDelay(pdMS_TO_TICKS(10));
    return ESP_OK;
}

static esp_err_t sila_st7701_send_init_commands(esp_lcd_panel_io_handle_t panel_io)
{
    for (size_t i = 0; i < sizeof(s_lcd_init_cmds) / sizeof(s_lcd_init_cmds[0]); ++i) {
        const sila_st7701_init_cmd_t *init_cmd = &s_lcd_init_cmds[i];
        ESP_RETURN_ON_ERROR(
            esp_lcd_panel_io_tx_param(panel_io, init_cmd->cmd, init_cmd->data, init_cmd->data_bytes),
            TAG, "下发 ST7701 初始化命令 0x%02X 失败", init_cmd->cmd);
        if (init_cmd->delay_ms > 0) {
            vTaskDelay(pdMS_TO_TICKS(init_cmd->delay_ms));
        }
    }
    return ESP_OK;
}

esp_err_t st7701_lcd_init(esp_lcd_panel_handle_t *out_panel,
                          esp_lcd_panel_io_handle_t *out_panel_io)
{
    ESP_RETURN_ON_FALSE(out_panel_io != NULL && out_panel != NULL,
                        ESP_ERR_INVALID_ARG, TAG, "显示输出句柄为空");

    gpio_config_t bl_config = { .pin_bit_mask = 1ULL << GPIO_NUM_30, .mode = GPIO_MODE_OUTPUT };
    ESP_RETURN_ON_ERROR(gpio_config(&bl_config), TAG, "配置背光引脚失败");
    st7701_lcd_set_backlight(false);

    esp_ldo_channel_config_t ldo_config = {
        .chan_id = 3,
        .voltage_mv = 2500,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_config, &s_phy_ldo),
                        TAG, "申请 MIPI DSI PHY LDO 失败");
    ESP_LOGI(TAG, "MIPI DSI PHY 电源已启用：LDO通道=%d 电压=%dmV",
             3, 2500);

    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = 2,
        // 0 = 让驱动按芯片版本选 PHY PLL 参考时钟：P4 v1.x 用 PLL_F20M，P4X(v3.x) 用 XTAL。
        // 旧宏 MIPI_DSI_PHY_CLK_SRC_DEFAULT 固定为 PLL_F20M，在 v3.x 上会在 esp_lcd_new_dsi_bus 里 abort()。
        .phy_clk_src = 0,
        .lane_bit_rate_mbps = 400,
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
        .dpi_clock_freq_mhz = 20,
        #if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 0, 0)
        .pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565,
#endif
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
        .num_fbs = PANEL_FRAMEBUFFERS,
        .video_timing = {
            .h_size = 480,
            .v_size = 480,
            .hsync_back_porch = 40,
            .hsync_pulse_width = 20,
            .hsync_front_porch = 40,
            .vsync_back_porch = 30,
            .vsync_pulse_width = 20,
            .vsync_front_porch = 30,
        },
        #if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 0, 0)
        .flags = { .use_dma2d = false },
#endif
    };

    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_dpi(dsi_bus, &dpi_config, &panel),
                        TAG, "创建 MIPI DPI 面板失败");
    ESP_RETURN_ON_ERROR(sila_st7701_hardware_reset(), TAG, "硬件复位 ST7701 失败");

    // 部分 v1.3 板卡不支持 DSI 读返回，通用驱动读取 0x04 会永久阻塞；板级只执行写命令。
    ESP_RETURN_ON_ERROR(sila_st7701_send_init_commands(panel_io),
                        TAG, "下发 ST7701 初始化序列失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "初始化 MIPI DPI 面板失败");

    *out_panel_io = panel_io;
    *out_panel = panel;
#if CONFIG_APP_PANEL_ST7701_2_1IN
    ESP_LOGI(TAG, "✅ ST7701 2.1 寸圆屏初始化完成：%dx%d RGB565 2Lane %dMbps，无触摸",
             480, 480, 400);
#else
    ESP_LOGI(TAG, "✅ ST7701 2.8 寸圆屏初始化完成：%dx%d RGB565 2Lane %dMbps，C7=0x00，已清除X轴反向位",
             480, 480, 400);
#endif
    return ESP_OK;
}
void st7701_lcd_set_backlight(bool on)
{
    gpio_set_level(GPIO_NUM_30, on ? 1 : 0);
}
