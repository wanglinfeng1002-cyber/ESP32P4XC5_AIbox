// -*- coding: utf-8 -*-
// ST7703 4 寸圆屏 720x720 MIPI-DSI（本批次模组无触摸），自包含为一份 lcd_panel_desc_t。
//
// 初始化序列与时序来自厂家规格书：
//   《4.0圆形-8685 _IPS_code_正掃_PIC_2power_2lane_V5.2_20230706》
//   由脚本逐条转换 DSI_CMD/DSI_PA，并按 "DSI_CMD 首参 = 命令字 + 参数字节数"
//   做过长度自检（23 条命令全部吻合），未手抄。
//
// ⚠️ 对厂家代码做的唯一实质修正（其余逐字保留）：
//   0xBA(SETMIPI) 第 1 字节 0x33 → 0x31。厂家代码里留的是 4-lane 配置值，
//   但本文件名与本板都是 2-lane（其自带注释亦写明 "33 4 lane / 32 3 lane /
//   31 2lane"），ESP32-P4 也只有 2 条数据 lane。不改会导致 DSI 链路不同步。
//
// 时序换算（厂家给的 porch 值）：
//   htotal = 720 + HSA120 + HBP120 + HFP120 = 1080
//   vtotal = 720 + VSA4  + VBP16  + VFP16  = 756
//   60Hz → 1080 x 756 x 60 ≈ 49.0 MHz，故 dpi_clock_freq_mhz = 49。
//   lane 速率下限 = 49MHz x 16bpp / 2lane ≈ 392Mbps，取 480Mbps 留余量
//   （与本仓库另一块 ST7703 屏一致，该值在本 SoC 上已验证可用）。

#include "st7703_4in_round_lcd.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st7703.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "lvgl.h"

#include "lcd_panel.h"

static const char *TAG = "st7703_4in_round";

// ============ MIPI DSI / DPI 参数 ============
#define LCD_BIT_PER_PIXEL               16
#define LCD_MIPI_DSI_LANE_NUM           2
#define LCD_MIPI_DSI_LANE_RATE_MBPS     480
#define DPI_CLK_FREQ_MHZ                49
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

static esp_ldo_channel_handle_t s_phy_ldo = NULL;

// ------------------------------------------------------------------
// 厂家初始化序列（逐条转换自规格书，勿凭直觉改）
// ------------------------------------------------------------------
static const st7703_lcd_init_cmd_t lcd_init_cmds[] = {
    {0xB9, (uint8_t[]){0xF1, 0x12, 0x87}, 3, 0},
    {0xB2, (uint8_t[]){0xB4, 0x03, 0x70}, 3, 0},
    {0xB3, (uint8_t[]){0x10, 0x10, 0x28, 0x28, 0x03, 0xFF, 0x00, 0x00, 0x00, 0x00}, 10, 0},  // SET RGB
    {0xB4, (uint8_t[]){0x80}, 1, 0},  // Set Panel Inversion
    {0xB5, (uint8_t[]){0x0A, 0x0A}, 2, 0},  // Set BGP
    {0xB6, (uint8_t[]){0x50, 0x50}, 2, 0},  // Set VCOM
    {0xB8, (uint8_t[]){0x25, 0x62, 0x20, 0x03}, 4, 0},  // Set ECP
    {0xBA, (uint8_t[]){0x31, 0x81, 0x05, 0xF9, 0x0E, 0x0E, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x44, 0x25, 0x00, 0x91, 0x0A, 0x00, 0x00, 0x01, 0x4F, 0x01, 0x00, 0x00, 0x37}, 27, 0},  // Set DSI
    {0xBC, (uint8_t[]){0x47}, 1, 0},  // Set VDC
    {0xBF, (uint8_t[]){0x02, 0x10, 0x00, 0x80, 0x04}, 5, 0},  // Set PCR
    {0xC0, (uint8_t[]){0x73, 0x73, 0x50, 0x50, 0x00, 0x00, 0x12, 0x73, 0x00}, 9, 0},  // Set SCR
    {0xC1, (uint8_t[]){0x83, 0xC0, 0x32, 0x32, 0x77, 0xF4, 0x77, 0x77, 0xCC, 0xCC, 0xFF, 0xFF, 0x11, 0x11, 0x00, 0x00, 0x32}, 17, 0},  // Set POWER VGH VGLHr{
    {0xC7, (uint8_t[]){0x10, 0x00, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0xED, 0xC5, 0x00, 0xA5}, 12, 0},
    {0xC8, (uint8_t[]){0x10, 0x40, 0x1E, 0x03}, 4, 0},
    {0xCC, (uint8_t[]){0x0B}, 1, 0},  // Set Panel
    {0xE0, (uint8_t[]){0x00, 0x0E, 0x1A, 0x29, 0x3A, 0x3F, 0x4C, 0x3E, 0x06, 0x0D, 0x0F, 0x13, 0x15, 0x13, 0x14, 0x11, 0x18, 0x00, 0x0E, 0x1A, 0x29, 0x3A, 0x3F, 0x4C, 0x3E, 0x06, 0x0D, 0x0F, 0x13, 0x14, 0x13, 0x15, 0x11, 0x18}, 34, 0},  // Set Gamma2.2
    {0xE1, (uint8_t[]){0x11, 0x11, 0x91, 0x00, 0x00, 0x00, 0x00}, 7, 0},
    {0xE3, (uint8_t[]){0x07, 0x07, 0x0B, 0x0B, 0x0B, 0x0B, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x84, 0xC0, 0x10}, 14, 0},  // Set EQ
    {0xE9, (uint8_t[]){0xC8, 0x10, 0x0A, 0x10, 0x0E, 0x80, 0x38, 0x12, 0x31, 0x23, 0x4F, 0x86, 0x80, 0x38, 0x47, 0x08, 0x18, 0x00, 0x10, 0x00, 0x00, 0x00, 0x18, 0x00, 0x10, 0x00, 0x00, 0x00, 0x88, 0xFF, 0x44, 0x46, 0x60, 0x02, 0x28, 0x88, 0x8F, 0xF0, 0x28, 0x88, 0xFF, 0x45, 0x57, 0x71, 0x13, 0x38, 0x88, 0x8F, 0xF1, 0x38, 0x00, 0x00, 0x00, 0x01, 0x00, 0x80, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 63, 0},  // Set GIP
    {0xEA, (uint8_t[]){0x96, 0x18, 0x00, 0x00, 0x00, 0xB4, 0x01, 0x0B, 0x41, 0x01, 0x02, 0x00, 0xFF, 0x88, 0x03, 0x31, 0x17, 0x75, 0x58, 0x88, 0x8F, 0xF2, 0x08, 0xFF, 0x88, 0x02, 0x20, 0x06, 0x64, 0x48, 0x88, 0x8F, 0xF2, 0x08, 0x23, 0x00, 0x00, 0x02, 0x9A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0x8B, 0x00, 0x00, 0x40, 0x80, 0x81, 0x40, 0x80, 0x81, 0x00}, 61, 0},  // Set GIP2
    {0xEF, (uint8_t[]){0xFF, 0xFF, 0x01}, 3, 0},
    {0x11, (uint8_t[]){0x00}, 0, 250},   // Sleep Out + 250ms
    {0x29, (uint8_t[]){0x00}, 0, 50},    // Display On + 50ms
};

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t st7703_4in_round_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                           const lcd_touch_pins_t *touch_pins,
                                           esp_lcd_panel_handle_t *out_panel,
                                           esp_lcd_panel_handle_t *out_ctrl,
                                           esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;   // 本批次模组无触摸
    ESP_RETURN_ON_FALSE(out_panel, ESP_ERR_INVALID_ARG, TAG, "out_panel 为空");

    // 0. 背光先关，等面板初始化完再开，避免上电花屏
    gpio_config_t bl_cfg = {
        .pin_bit_mask = 1ULL << pin_bl,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&bl_cfg), TAG, "背光脚配置失败");
    gpio_set_level(pin_bl, 0);

    // 1. 启用 DSI PHY 电源（内部 LDO）
    esp_ldo_channel_config_t ldo_cfg = {
        .chan_id = MIPI_DSI_PHY_PWR_LDO_CHAN,
        .voltage_mv = MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &s_phy_ldo), TAG, "申请 DSI PHY LDO 失败");
    ESP_LOGI(TAG, "⚡ MIPI DSI PHY 电源已启用（LDO ch%d, %dmV）",
             MIPI_DSI_PHY_PWR_LDO_CHAN, MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV);

    // 2. DSI 总线：2 lane @480Mbps
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    const esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = LCD_MIPI_DSI_LANE_NUM,
        // 0 = 让驱动按芯片版本选 PHY PLL 参考时钟：P4 v1.x 用 PLL_F20M，P4X(v3.x) 用 XTAL。
        // 旧宏 MIPI_DSI_PHY_CLK_SRC_DEFAULT 固定为 PLL_F20M，在 v3.x 上会在 esp_lcd_new_dsi_bus 里 abort()。
        .phy_clk_src = 0,
        .lane_bit_rate_mbps = LCD_MIPI_DSI_LANE_RATE_MBPS,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus), TAG, "新建 DSI 总线失败");

    // 3. DBI 命令接口（发送下面的厂家初始化命令）
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_dbi_io_config_t dbi_config = ST7703_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG, "新建 DBI IO 失败");

    // 4. DPI 视频时序（厂家值：HSA/HBP/HFP=120/120/120，VSA/VBP/VFP=4/16/16）
    esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = DPI_CLK_FREQ_MHZ,
        .pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565,
        .num_fbs = 2,
        .video_timing = {
            .h_size = ST7703_4IN_ROUND_H_RES,
            .v_size = ST7703_4IN_ROUND_V_RES,
            .hsync_pulse_width = 120,
            .hsync_back_porch = 120,
            .hsync_front_porch = 120,
            .vsync_pulse_width = 4,
            .vsync_back_porch = 16,
            .vsync_front_porch = 16,
        },
        .flags = { .use_dma2d = true },
    };

    // 5. 创建 ST7703 面板（带厂家专用 init_cmds，不用组件内置默认序列）
    st7703_vendor_config_t vendor_config = {
        .init_cmds = lcd_init_cmds,
        .init_cmds_size = sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]),
        .mipi_config = {
            .dsi_bus = dsi_bus,
            .dpi_config = &dpi_config,
        },
        .flags = { .use_mipi_interface = 1 },
    };
    const esp_lcd_panel_dev_config_t lcd_dev_config = {
        .reset_gpio_num = pin_rst,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = LCD_BIT_PER_PIXEL,
        .vendor_config = (void *)&vendor_config,
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7703(io, &lcd_dev_config, &panel), TAG, "新建 ST7703 面板失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "面板复位失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "开显示失败");

    // 6. 开背光
    gpio_set_level(pin_bl, 1);

    // ST7703 无独立 vendor 包装，绘制面板即控制面板
    *out_panel = panel;
    if (out_ctrl) {
        *out_ctrl = panel;
    }
    if (out_io) {
        *out_io = io;
    }
    ESP_LOGI(TAG, "✅ ST7703(4in 圆屏 8685) MIPI LCD 初始化完成（%dx%d, RGB565）",
             ST7703_4IN_ROUND_H_RES, ST7703_4IN_ROUND_V_RES);
    return ESP_OK;
}

// ------------------------------------------------------------------
// 面板描述（720x720 圆屏，无触摸）
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_st7703_4in_round = {
    .name = "ST7703 4in Round",
    .h_res = ST7703_4IN_ROUND_H_RES,
    .v_res = ST7703_4IN_ROUND_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB565,
    .buffer_px = ST7703_4IN_ROUND_H_RES * 50,
    .double_buffer = false,
    .buff_dma = true,
    .buff_spiram = false,
    .sw_rotate = true,
    .direct_mode = false,
    .avoid_tearing = false,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = st7703_4in_round_lcd_init,
    .touch_attach = NULL,
};
