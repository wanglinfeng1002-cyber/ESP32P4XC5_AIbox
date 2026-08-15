// -*- coding: utf-8 -*-
// FL7707N 9.2 寸 462x1920 MIPI-DSI 长条屏（AV092K5U-N10 IPS，反扫，无触摸）。
// 初始化序列来自厂家 "FL7707N_AV092K5U-N10_IPS_Code_反掃_2 Power_V4.3_20230413"。
//
// FL7707N 与本仓库已有的 FL7703 同族、命令通道一致（都是 0xB9 F1 12 87 解锁后
// 走 DCS 长写），所以直接复用 esp_lcd_fl7703 组件，只换初始化命令表与视频时序。
//
// 相对厂家原文的两处必要改动：
//   1. 0xBA 首字节 0x33→0x31：厂家默认 4 lane，ESP32-P4 硬件只有 2 lane。
//      （原文注释 "33 4 lane 32 3 lane"，组件里 FL7703NI 表同样用 0x31 跑 2 lane。）
//   2. 0xEA 的厂家长度字段写的是 0x40(=63 参数)，但实际只列了 61 个参数；
//      按实际参数个数发送，与组件内 FL7703NI 表的处理一致。
//
// 厂家时序：462x1920，HSA22/HBP118/HFP118 → htotal 720；VSA4/VBP20/VFP16 → vtotal 1960。
// 60Hz 需要 84.672MHz 像素时钟，不是 IDF 默认 DPI 时钟源的整数分频；取 80MHz
// （240/3）后刷新率约 56.7Hz。2 Lane 750Mbps ≥ 80MHz×16bpp/2=640Mbps，突发模式够用。
//
// ⚠️ 未经实机验证：本屏的方向、极性、刷新率均按厂家文档推导，首次点亮后按需调整。

#include "fl7707n_9_2in_lcd.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_fl7703.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "lcd_panel.h"

static const char *TAG = "fl7707n_lcd";

// ============ MIPI DSI PHY 供电（内部 LDO，与其他屏一致）============
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

#define LCD_BIT_PER_PIXEL               16
#define FL7707N_DPI_CLK_MHZ             80
#define FL7707N_LANE_RATE_MBPS          750

static esp_ldo_channel_handle_t s_phy_ldo = NULL;

// ------------------------------------------------------------------
// 厂家初始化序列（逐条对应 .txt 里的 DSI_CMD/DSI_PA）
// ------------------------------------------------------------------
static const fl7703_lcd_init_cmd_t fl7707n_init_cmds[] = {
    {0xB9, (uint8_t[]){0xF1, 0x12, 0x87}, 3, 0},
    {0xB2, (uint8_t[]){0xE0, 0x05, 0x78}, 3, 0},
    // SET RGB
    {0xB3, (uint8_t[]){0x10, 0x10, 0x28, 0x28, 0x03, 0xFF, 0x00, 0x00, 0x00, 0x00}, 10, 0},
    {0xB4, (uint8_t[]){0x80}, 1, 0},                    // Panel Inversion
    {0xB5, (uint8_t[]){0x08, 0x08}, 2, 0},              // BGP: vref / nvref
    {0xB6, (uint8_t[]){0x68, 0x68}, 2, 0},              // VCOM: F_VCOM / B_VCOM
    // 首字节 0x25 = Power IC Mode（0x75 才是 3 Power Mode），本屏为 2 Power
    {0xB8, (uint8_t[]){0x25, 0x22, 0xF0, 0x63}, 4, 0},
    // SET DSI：首字节 0x31 = 2 lane（厂家原文 0x33 是 4 lane，P4 只有 2 lane）
    {0xBA, (uint8_t[]){0x31, 0x81, 0x05, 0xF9, 0x0E, 0x0E, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                       0x44, 0x25, 0x00, 0x91, 0x0A, 0x00, 0x00, 0x01, 0x4F, 0x01, 0x00, 0x00, 0x37}, 27, 0},
    {0xBC, (uint8_t[]){0x47}, 1, 0},                    // VDC
    {0xBF, (uint8_t[]){0x02, 0x10, 0x00, 0x80, 0x04}, 5, 0},   // PCR
    {0xC0, (uint8_t[]){0x73, 0x73, 0x50, 0x50, 0x00, 0x00, 0x12, 0x73, 0x00}, 9, 0},   // SCR
    // POWER VGH/VGL
    {0xC1, (uint8_t[]){0x25, 0x00, 0x32, 0x32, 0x77, 0xE4, 0x77, 0x77, 0xCC, 0xCC, 0xFF, 0xFF, 0x11, 0x11,
                       0x00, 0x00, 0x32}, 17, 0},
    {0xC7, (uint8_t[]){0x10, 0x00, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0xED, 0xC7, 0x00, 0xA5}, 12, 0},
    {0xC8, (uint8_t[]){0x10, 0x40, 0x1E, 0x03}, 4, 0},
    // Set Panel 扫描方向：0x07 反扫（厂家原文值），0x0B 为正扫。
    // ⚠️ 实测单改这一个字节切正扫会显示异常：本文件的 GIP 表(0xE9/0xEA 里的 COS
    //    扫描序列)是配着反扫做的，两者必须成套换。要正扫得找厂家要正扫版初始化。
    {0xCC, (uint8_t[]){0x07}, 1, 0},
    // Gamma 2.2（正负极性各 17 段）
    {0xE0, (uint8_t[]){0x00, 0x09, 0x0F, 0x2B, 0x3D, 0x3F, 0x44, 0x3D, 0x06, 0x0B, 0x0E, 0x12, 0x15, 0x12,
                       0x14, 0x13, 0x1A, 0x00, 0x09, 0x0F, 0x2B, 0x3D, 0x3F, 0x44, 0x3D, 0x06, 0x0B, 0x0E,
                       0x12, 0x15, 0x12, 0x14, 0x13, 0x1A}, 34, 0},
    {0xE1, (uint8_t[]){0x11, 0x11, 0x91, 0x00, 0x00, 0x00, 0x00}, 7, 0},
    // Set EQ
    {0xE3, (uint8_t[]){0x07, 0x07, 0x0B, 0x0B, 0x0B, 0x0B, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x04, 0xC0, 0x10}, 14, 0},
    // Set GIP
    {0xE9, (uint8_t[]){0xC8, 0x10, 0x0A, 0x10, 0x0E, 0x80, 0x45, 0x12, 0x31, 0x23, 0x4F, 0x86, 0x80, 0x45,
                       0x47, 0x08, 0x00, 0xC0, 0x01, 0x00, 0x00, 0x00, 0x00, 0xC0, 0x01, 0x00, 0x00, 0x00,
                       0x4A, 0xBF, 0x88, 0x11, 0x33, 0x55, 0x77, 0x31, 0x88, 0x88, 0x88,
                       0x4A, 0xBF, 0x88, 0x00, 0x22, 0x44, 0x66, 0x20, 0x88, 0x88, 0x88,
                       0x00, 0x00, 0x00, 0x01, 0x00, 0x80, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 63, 0},
    // Set GIP2
    {0xEA, (uint8_t[]){0x96, 0x18, 0x00, 0x00, 0x00, 0xB4, 0x01, 0x0B, 0x41, 0x01, 0x02, 0x00,
                       0x4A, 0xB8, 0xF8, 0x66, 0x44, 0x22, 0x00, 0x02, 0x88, 0x88, 0x88,
                       0x4A, 0xB8, 0xF8, 0x77, 0x55, 0x33, 0x11, 0x13, 0x88, 0x88, 0x88,
                       0x23, 0x00, 0x00, 0x00, 0x70, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                       0x00, 0x00, 0x00, 0x07, 0x8B, 0x00, 0x00, 0x40, 0x80, 0x81, 0x40, 0x80, 0x81,
                       0x00}, 61, 0},
    {0xEF, (uint8_t[]){0xFF, 0xFF, 0x01}, 3, 0},
    {0x11, (uint8_t[]){0x00}, 0, 250},                  // Sleep Out
    {0x29, (uint8_t[]){0x00}, 0, 50},                   // Display On
};

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t fl7707n_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                  const lcd_touch_pins_t *touch_pins,
                                  esp_lcd_panel_handle_t *out_panel,
                                  esp_lcd_panel_handle_t *out_ctrl,
                                  esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;   // 本屏无触摸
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

    // 2. DSI 总线
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = FL7703_PANEL_BUS_DSI_2CH_CONFIG();
    bus_config.lane_bit_rate_mbps = FL7707N_LANE_RATE_MBPS;
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus), TAG, "新建 DSI 总线失败");
    ESP_LOGI(TAG, "📡 DSI 已配置为 %d Lane @ %dMbps",
             bus_config.num_data_lanes, FL7707N_LANE_RATE_MBPS);

    // 3. DBI 命令接口（下发厂家序列用）
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_dbi_io_config_t dbi_config = FL7703_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG, "新建 DBI IO 失败");

    // 4. DPI 视频时序（来自厂家 .txt 的 Width/Height 与前后肩定义）
    esp_lcd_dpi_panel_config_t dpi_config = {
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = FL7707N_DPI_CLK_MHZ,
        .virtual_channel = 0,
        .pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565,
        .num_fbs = 2,
        .video_timing = {
            .h_size = FL7707N_9_2IN_H_RES,
            .v_size = FL7707N_9_2IN_V_RES,
            .hsync_pulse_width = 22,
            .hsync_back_porch  = 118,
            .hsync_front_porch = 118,   // htotal = 720
            .vsync_pulse_width = 4,
            .vsync_back_porch  = 20,
            .vsync_front_porch = 16,    // vtotal = 1960
        },
        .flags.use_dma2d = false,
    };

    // 5. 创建面板（复用 FL7703 驱动，喂本屏自己的命令表）
    fl7703_vendor_config_t vendor_config = {
        .init_cmds = fl7707n_init_cmds,
        .init_cmds_size = sizeof(fl7707n_init_cmds) / sizeof(fl7707n_init_cmds[0]),
        .flags = { .use_mipi_interface = 1 },
        .mipi_config = {
            .mipi_dsi_bus = dsi_bus,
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
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_fl7703(io, &lcd_dev_config, &panel), TAG, "新建 FL7707N 面板失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "面板复位失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "开显示失败");

    // 6. 开背光
    gpio_set_level(pin_bl, 1);

    // FL7703 驱动直接返回底层 DPI 面板句柄（仅覆写其操作函数），绘制面板即控制面板
    *out_panel = panel;
    if (out_ctrl) {
        *out_ctrl = panel;
    }
    if (out_io) {
        *out_io = io;
    }
    ESP_LOGI(TAG, "✅ FL7707N MIPI LCD 初始化完成（%dx%d, RGB565, DPI %dMHz≈%dHz）",
             FL7707N_9_2IN_H_RES, FL7707N_9_2IN_V_RES, FL7707N_DPI_CLK_MHZ,
             (FL7707N_DPI_CLK_MHZ * 1000000) / (720 * 1960));
    return ESP_OK;
}

// ------------------------------------------------------------------
// 面板描述
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_fl7707n_9_2in = {
    .name = "FL7707N 9.2in",
    .h_res = FL7707N_9_2IN_H_RES,
    .v_res = FL7707N_9_2IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB565,
    // 462x1920 全屏 887k 像素，取 1/4 做绘制缓冲（RGB565 约 433KB ×2，走 PSRAM）
    .buffer_px = FL7707N_9_2IN_H_RES * FL7707N_9_2IN_V_RES / 4,
    .double_buffer = true,
    .buff_dma = false,
    .buff_spiram = true,
    .sw_rotate = true,
    .direct_mode = false,
    .avoid_tearing = false,
    // 开机为竖屏。上下方向由面板扫描方向(0xCC)解决，这里不需要再叠 LVGL 旋转。
    // 横屏由 BOOT 键(GPIO35)切换，见 rotate_key.c。
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = fl7707n_lcd_init,
    .touch_attach = NULL,
};
