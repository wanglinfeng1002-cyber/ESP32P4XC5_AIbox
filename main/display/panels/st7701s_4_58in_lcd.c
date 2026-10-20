// -*- coding: utf-8 -*-
// ST7701S 320x960 MIPI-DSI 长条屏（4.58 寸，海量视界 HL046AQV8844ANT，面板 AUO H458VAT01，IPS，无触摸）。
// 初始化序列来自厂家 "ST7701S_AUO4.58IPS(H458VAT01)_320960-G2.2_FW V1.2.INI"，
// 规格来自 "Sepcification_HL046AQV8844ANT(MIPI)-V1.0"（MIPI 2 Lane，VCI 2.8V，IOVCC 1.8V）。
// 复位、DSI PHY 供电与组件用法沿用已在 P4X 上点亮的 2.1 寸 ST7701 驱动。
//
// 相对厂家 INI 的改动：
//   1. 0x3A 由 0x66(RGB666) 改为 0x55(RGB565)：INI 面向 RGB 并口，本工程 DSI 走 16bpp，
//      与仓库其余 ST7701 屏一致。
//   2. 规格书时序表标题写 "480RGB X 960"（通用模板），本屏实际 320 列，按 320 宽使用其前后肩：
//      HSW/HBP/HFP=20/20/40，VSW/VBP/VFP=2/17/14。
//   3. 源极偏移：IC 按 480 列排布，面板 320 列接在第 80～399 列。DPI 每行发 480 像素
//      （htotal 560 / vtotal 993），画面由显示层写到第 80 列起；DCLK 取 34MHz 约 61Hz，
//      接近规格书典型 33MHz。
//
// ⚠️ 未经实机验证：方向、极性、刷新率按厂家文档推导，首次点亮后按需调整。

#include "st7701s_4_58in_lcd.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st7701.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "lcd_panel.h"

static const char *TAG = "st7701s_4_58in";

// ============ MIPI DSI 参数（与范例一致）============
#define LCD_BIT_PER_PIXEL               16
#define LCD_MIPI_DSI_LANE_NUM           2
#define LCD_MIPI_DSI_LANE_RATE_MBPS     400
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500
#define DPI_CLK_FREQ_MHZ                34

static esp_ldo_channel_handle_t s_phy_ldo = NULL;

// 厂家 INI 逐条移植（Command/Parameter → 一行一条命令）
static const st7701_lcd_init_cmd_t lcd_init_cmds[] = {
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x13}, 5, 0},
    {0xEF, (uint8_t[]){0x08}, 1, 0},
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x10}, 5, 0},   // Page BK0
    {0xC0, (uint8_t[]){0x77, 0x00}, 2, 0},                     // 显示行数 (0x77+1)*8 = 960
    {0xC1, (uint8_t[]){0x09, 0x08}, 2, 0},
    {0xC2, (uint8_t[]){0x07, 0x02}, 2, 0},
    {0xCC, (uint8_t[]){0x10}, 1, 0},
    {0xB0, (uint8_t[]){0x40, 0x14, 0x59, 0x10, 0x12, 0x08, 0x03, 0x09,
                       0x05, 0x1E, 0x05, 0x14, 0x10, 0x68, 0x33, 0x15}, 16, 0},   // 正 Gamma
    {0xB1, (uint8_t[]){0x40, 0x08, 0x53, 0x09, 0x11, 0x09, 0x02, 0x07,
                       0x09, 0x1A, 0x04, 0x12, 0x12, 0x64, 0x29, 0x29}, 16, 0},   // 负 Gamma
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x11}, 5, 0},   // Page BK1：电源
    {0xB0, (uint8_t[]){0x6D}, 1, 0},
    {0xB1, (uint8_t[]){0x1D}, 1, 0},
    {0xB2, (uint8_t[]){0x87}, 1, 0},
    {0xB3, (uint8_t[]){0x80}, 1, 0},
    {0xB5, (uint8_t[]){0x49}, 1, 0},
    {0xB7, (uint8_t[]){0x85}, 1, 0},
    {0xB8, (uint8_t[]){0x20}, 1, 0},
    {0xC1, (uint8_t[]){0x78}, 1, 0},
    {0xC2, (uint8_t[]){0x78}, 1, 0},
    {0xD0, (uint8_t[]){0x88}, 1, 0},
    {0xE0, (uint8_t[]){0x00, 0x00, 0x02}, 3, 0},             // GIP
    {0xE1, (uint8_t[]){0x02, 0x8C, 0x00, 0x00, 0x03, 0x8C, 0x00, 0x00, 0x00, 0x33, 0x33}, 11, 0},
    {0xE2, (uint8_t[]){0x33, 0x33, 0x33, 0x33, 0xC9, 0x3C, 0x00, 0x00, 0xCA, 0x3C, 0x00, 0x00, 0x00}, 13, 0},
    {0xE3, (uint8_t[]){0x00, 0x00, 0x33, 0x33}, 4, 0},
    {0xE4, (uint8_t[]){0x44, 0x44}, 2, 0},
    {0xE5, (uint8_t[]){0x05, 0xCD, 0x82, 0x82, 0x01, 0xC9, 0x82, 0x82,
                       0x07, 0xCF, 0x82, 0x82, 0x03, 0xCB, 0x82, 0x82}, 16, 0},
    {0xE6, (uint8_t[]){0x00, 0x00, 0x33, 0x33}, 4, 0},
    {0xE7, (uint8_t[]){0x44, 0x44}, 2, 0},
    {0xE8, (uint8_t[]){0x06, 0xCE, 0x82, 0x82, 0x02, 0xCA, 0x82, 0x82,
                       0x08, 0xD0, 0x82, 0x82, 0x04, 0xCC, 0x82, 0x82}, 16, 0},
    {0xEB, (uint8_t[]){0x00, 0x01, 0xE4, 0xE4, 0x88, 0x00, 0x40}, 7, 0},
    {0xEC, (uint8_t[]){0x00, 0x00, 0x00}, 3, 0},
    {0xED, (uint8_t[]){0xFF, 0xF0, 0x07, 0x65, 0x4F, 0xFC, 0xC2, 0x2F,
                       0xF2, 0x2C, 0xCF, 0xF4, 0x56, 0x70, 0x0F, 0xFF}, 16, 0},
    {0xEF, (uint8_t[]){0x08, 0x08, 0x08, 0x45, 0x3F, 0x54}, 6, 0},
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x00}, 5, 0},   // 回到命令页
    {0x11, NULL, 0, 120},                                      // 退出睡眠
    {0x35, (uint8_t[]){0x00}, 1, 0},                           // 开 TE
    {0x3A, (uint8_t[]){0x55}, 1, 0},                           // RGB565（INI 原为 0x66）
    {0x29, NULL, 0, 0},                                        // 显示开启
};

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t st7701s_4_58in_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                       const lcd_touch_pins_t *touch_pins,
                                       esp_lcd_panel_handle_t *out_panel,
                                       esp_lcd_panel_handle_t *out_ctrl,
                                       esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;
    ESP_RETURN_ON_FALSE(out_panel, ESP_ERR_INVALID_ARG, TAG, "out_panel 为空");

    // 0. 背光脚配置为输出，先关掉（本板 BL 高=亮；若模组背光反相需自行取反）
    gpio_config_t bl_cfg = {
        .pin_bit_mask = 1ULL << pin_bl,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&bl_cfg), TAG, "背光脚配置失败");
    gpio_set_level(pin_bl, 0);

    // 1. 硬件复位（高 5ms → 低 10ms → 高 20ms，与范例一致，避免重启后撕裂）
    gpio_config_t rst_cfg = {
        .pin_bit_mask = 1ULL << pin_rst,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&rst_cfg), TAG, "复位脚配置失败");
    gpio_set_level(pin_rst, 1);
    vTaskDelay(pdMS_TO_TICKS(5));
    gpio_set_level(pin_rst, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(pin_rst, 1);
    vTaskDelay(pdMS_TO_TICKS(20));

    // 2. 启用 DSI PHY 电源（内部 LDO）
    esp_ldo_channel_config_t ldo_cfg = {
        .chan_id = MIPI_DSI_PHY_PWR_LDO_CHAN,
        .voltage_mv = MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &s_phy_ldo), TAG, "申请 DSI PHY LDO 失败");
    ESP_LOGI(TAG, "⚡ MIPI DSI PHY 电源已启用（LDO ch%d, %dmV）",
             MIPI_DSI_PHY_PWR_LDO_CHAN, MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV);

    // 3. 新建 MIPI DSI 总线（2 lane, 400Mbps）
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = LCD_MIPI_DSI_LANE_NUM,
        // 0 = 让驱动按芯片版本选 PHY PLL 参考时钟：P4 v1.x 用 PLL_F20M，P4X(v3.x) 用 XTAL。
        // 旧宏 MIPI_DSI_PHY_CLK_SRC_DEFAULT 固定为 PLL_F20M，在 v3.x 上会在 esp_lcd_new_dsi_bus 里 abort()。
        .phy_clk_src = 0,
        .lane_bit_rate_mbps = LCD_MIPI_DSI_LANE_RATE_MBPS,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus), TAG, "新建 DSI 总线失败");

    // 4. DBI 命令接口
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_dbi_io_config_t dbi_config = ST7701_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG, "新建 DBI IO 失败");

    // 5. DPI 视频时序（每行 480 像素 RGB565, DPI 34MHz≈61Hz，前后肩取自规格书 6.2 节）
    esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = DPI_CLK_FREQ_MHZ,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
        // MJPEG 三缓冲为旧帧退出扫描留出余量，避免双缓冲等待压低 30 FPS 播放速度。
        .num_fbs = 3,
        .video_timing = {
            .h_size = ST7701S_4_58IN_DPI_H_RES,
            .v_size = ST7701S_4_58IN_V_RES,
            .hsync_pulse_width = 20,
            .hsync_back_porch = 20,
            .hsync_front_porch = 40,   // htotal = 560
            .vsync_pulse_width = 2,
            .vsync_back_porch = 17,
            .vsync_front_porch = 14,   // vtotal = 993
        },
    };

    // 6. 创建 ST7701 面板（带 4.58 寸厂家初始化命令序列）
    st7701_vendor_config_t vendor_config = {
        .init_cmds = lcd_init_cmds,
        .init_cmds_size = sizeof(lcd_init_cmds) / sizeof(st7701_lcd_init_cmd_t),
        .flags = { .use_mipi_interface = 1 },
        .mipi_config = {
            .dsi_bus = dsi_bus,
            .dpi_config = &dpi_config,
        },
    };
    const esp_lcd_panel_dev_config_t lcd_dev_config = {
        .reset_gpio_num = pin_rst,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = LCD_BIT_PER_PIXEL,
        .vendor_config = (void *)&vendor_config,
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7701(io, &lcd_dev_config, &panel), TAG, "新建 ST7701 面板失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "面板复位失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "开显示失败");

    // 7. 开背光
    gpio_set_level(pin_bl, 1);

    // ST7701 无独立 vendor 包装，绘制面板即控制面板
    *out_panel = panel;
    if (out_ctrl) {
        *out_ctrl = panel;
    }
    if (out_io) {
        *out_io = io;
    }
    ESP_LOGI(TAG, "✅ ST7701S(4.58in) MIPI LCD 初始化完成（%dx%d, RGB565）",
             ST7701S_4_58IN_H_RES, ST7701S_4_58IN_V_RES);
    return ESP_OK;
}

// ------------------------------------------------------------------
// 面板描述（此板无触摸，touch_attach = NULL）
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_st7701s_4_58in = {
    .video_id = "st7701s_4_58in",
    .name = "ST7701S 4.58in",
    .h_res = ST7701S_4_58IN_H_RES,
    .v_res = ST7701S_4_58IN_V_RES,
    .dpi_h_res = ST7701S_4_58IN_DPI_H_RES,
    .dpi_x_offset = ST7701S_4_58IN_DPI_X_OFFSET,
    .color_format = LV_COLOR_FORMAT_RGB565,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = st7701s_4_58in_lcd_init,
    .touch_attach = NULL,
};
