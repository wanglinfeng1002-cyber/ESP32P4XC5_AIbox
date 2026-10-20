// -*- coding: utf-8 -*-
// GC9503 360x960 MIPI-DSI 长条屏（6.36 寸，模组 JBS636VAN01-P2，IPS，无触摸）。
// 规格来自《SPEC-JBS636VAN01-P2》V1.0：驱动 IC GC9503，MIPI 2 Lane，VDD 3.3V，
// 40Pin FPC 无触摸引脚；背光 3 串 4 并 12 颗 LED，VF 16.8～19.2V / 80mA（需板载升压支持）。
// 初始化序列来自厂家《6.36_正扫》《6.36反扫》（39 条命令，两份只差 0x80 / 0xB1 / 0x6D 三条
// 扫描方向相关寄存器），用 GC9503_6_36IN_REVERSE_SCAN 选择；另补发 DCS 0x3A，共 40 条。
//
// 厂家时序：HS/HBP/HFP=8/20/20，VS/VBP/VFP=2/20/32，60Hz，"MIPI CLK 200Mbps"。
// 按 360 列算 htotal 408 / vtotal 1014，60Hz 需 PCLK≈24.8MHz，RGB565 每 Lane 约 199Mbps，与厂家
// 200Mbps 吻合，因此默认全链路 RGB565，并补发 DCS 0x3A=0x55（厂家序列未设像素格式）。
// 源极偏移（实测）：IC 按 480 列排布，面板 360 列接在第 60～419 列；DPI 每行发 480 像素
// （htotal 528），画面由 lcd_display.c 写到第 60 列起，前后肩保持厂家值。
// 厂家序列为 MTK push_table 格式，对应 DCS 写，经 DBI 命令口 esp_lcd_panel_io_tx_param 下发。
//
// ⚠️ 未经实机验证：首次点亮时
//   - 画面上下/左右颠倒：改 GC9503_6_36IN_REVERSE_SCAN；
//   - 颜色异常或花屏：试 GC9503_6_36IN_RGB888=1（RGB888 + 0x3A=0x77）；
//   - 黑屏：打开 GC9503_6_36IN_TEST_PATTERN 看 DSI 视频链路是否通，再查背光升压；
//   - 画面左右仍有错位：微调 GC9503_6_36IN_DPI_X_OFFSET（见 gc9503_6_36in_lcd.h）。

#include "gc9503_6_36in_lcd.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "lcd_panel.h"

static const char *TAG = "gc9503_6_36in";

// 0 = 厂家「正扫」序列；1 = 「反扫」序列（画面上下/左右颠倒时切换）
#ifndef GC9503_6_36IN_REVERSE_SCAN
#define GC9503_6_36IN_REVERSE_SCAN 0
#endif
// 0 = RGB565（默认，对应厂家 200Mbps）；1 = RGB888
#ifndef GC9503_6_36IN_RGB888
#define GC9503_6_36IN_RGB888 0
#endif
// 1 = 启动 DPI 硬件彩条，用于判断黑屏是 DSI 链路还是 LVGL/帧缓冲问题
#ifndef GC9503_6_36IN_TEST_PATTERN
#define GC9503_6_36IN_TEST_PATTERN 0
#endif

#if GC9503_6_36IN_RGB888
#define LCD_IO_COLOR_FORMAT    LCD_COLOR_FMT_RGB888
#define LCD_LV_COLOR_FORMAT    LV_COLOR_FORMAT_RGB888
#define LCD_DCS_COLMOD         0x77
#else
#define LCD_IO_COLOR_FORMAT    LCD_COLOR_FMT_RGB565
#define LCD_LV_COLOR_FORMAT    LV_COLOR_FORMAT_RGB565
#define LCD_DCS_COLMOD         0x55
#endif

// ============ MIPI DSI 参数 ============
#define LCD_MIPI_DSI_LANE_NUM           2
// 每行 480 像素 @30MHz：RGB565 约 240Mbps/Lane，RGB888 约 360Mbps/Lane；取 400 两者都有余量
#define LCD_MIPI_DSI_LANE_RATE_MBPS     400
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500
// 240MHz 整数 8 分频：驱动不再自动改时钟并压缩 HFP（25MHz 实测被改为 24MHz、HFP 20→4）。
// htotal 528 x vtotal 1014 @ 30MHz ≈ 56Hz
#define DPI_CLK_FREQ_MHZ                30
#define LCD_H_TOTAL                     (GC9503_6_36IN_DPI_H_RES + 8 + 20 + 20)
#define LCD_V_TOTAL                     (GC9503_6_36IN_V_RES + 2 + 20 + 32)

static esp_ldo_channel_handle_t s_phy_ldo = NULL;

// 一条初始化命令：命令字 + 参数 + 参数字节数 + 之后的延时(ms)
typedef struct {
    uint8_t cmd;
    const uint8_t *data;
    size_t data_bytes;
    unsigned int delay_ms;
} gc9503_init_cmd_t;

// 厂家序列逐条转换（勿凭直觉改）；正扫与反扫仅 0x80 / 0xB1 / 0x6D 不同
#if GC9503_6_36IN_REVERSE_SCAN
#define GC9503_SCAN_80   0x54
#define GC9503_SCAN_B1   0x33
#define GC9503_SCAN_6D   0x0c, 0x03, 0x1e, 0x02, 0x08, 0x1a, 0x19, 0x03, 0x0d, 0x0e, 0x0f, 0x10, \
                         0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x11, 0x12, 0x13, 0x14, \
                         0x03, 0x19, 0x1a, 0x07, 0x01, 0x1E, 0x03, 0x0c
#else
#define GC9503_SCAN_80   0x4a
#define GC9503_SCAN_B1   0x30
#define GC9503_SCAN_6D   0x03, 0x03, 0x1e, 0x02, 0x08, 0x1a, 0x19, 0x0d, 0x11, 0x12, 0x13, 0x14, \
                         0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x0c, 0x0b, 0x0a, 0x09, \
                         0x0d, 0x19, 0x1a, 0x07, 0x01, 0x1E, 0x03, 0x03
#endif

// 52 字节 Gamma 表，D1～D6 六组相同
#define GC9503_GAMMA                                                                         \
    0x00, 0x00, 0x00, 0x10, 0x00, 0x22, 0x00, 0x2c, 0x00, 0x2e, 0x00, 0x56, 0x00, 0x58,     \
    0x00, 0x7c, 0x00, 0x9a, 0x00, 0xce, 0x00, 0xfa, 0x01, 0x4c, 0x01, 0x94, 0x01, 0x96,     \
    0x01, 0xda, 0x02, 0x32, 0x02, 0x76, 0x02, 0xcc, 0x03, 0x18, 0x03, 0x55, 0x03, 0x6b,     \
    0x03, 0x9b, 0x03, 0xac, 0x03, 0xb8, 0x03, 0xe0, 0x03, 0xFF

static const gc9503_init_cmd_t lcd_init_cmds[] = {
    {0xF0, (uint8_t[]){0x55, 0xAA, 0x52, 0x08, 0x00}, 5, 0},
    {0xF6, (uint8_t[]){0x5A, 0x87}, 2, 0},
    {0xC1, (uint8_t[]){0x3F}, 1, 0},
    {0xCD, (uint8_t[]){0x25}, 1, 0},
    {0xC9, (uint8_t[]){0x10}, 1, 0},
    {0xF8, (uint8_t[]){0x8A}, 1, 0},
    {0xAC, (uint8_t[]){0x45}, 1, 0},
    {0xA7, (uint8_t[]){0x47}, 1, 0},
    {0xA0, (uint8_t[]){0xCC}, 1, 0},
    {0x86, (uint8_t[]){0x99, 0xA3, 0xA3, 0x31}, 4, 0},
    {0xFA, (uint8_t[]){0x08, 0x08, 0x00, 0x04}, 4, 0},
    {0xA3, (uint8_t[]){0x6E}, 1, 0},
    {0xFD, (uint8_t[]){0x28, 0x3C, 0x00}, 3, 0},
    {0x9A, (uint8_t[]){0x4a}, 1, 0},
    {0x9B, (uint8_t[]){0x22}, 1, 0},
    {0x82, (uint8_t[]){0x00, 0x00}, 2, 0},
    {0x80, (uint8_t[]){GC9503_SCAN_80}, 1, 0},
    {0xB1, (uint8_t[]){GC9503_SCAN_B1}, 1, 0},
    {0x7A, (uint8_t[]){0x0F, 0x13}, 2, 0},
    {0x7B, (uint8_t[]){0x0F, 0x13}, 2, 0},
    {0x6D, (uint8_t[]){GC9503_SCAN_6D}, 32, 0},
    {0x64, (uint8_t[]){0x38, 0x04, 0x03, 0xc4, 0x03, 0x03, 0x38, 0x02,
                       0x03, 0xc6, 0x03, 0x03, 0x2C, 0x7A, 0x2C, 0x7A}, 16, 0},
    {0x65, (uint8_t[]){0x38, 0x08, 0x03, 0xc0, 0x03, 0x03, 0x38, 0x06,
                       0x03, 0xc2, 0x03, 0x03, 0x2C, 0x7A, 0x2C, 0x7A}, 16, 0},
    {0x66, (uint8_t[]){0x83, 0xd0, 0x03, 0xc4, 0x03, 0x03, 0x83, 0xd0,
                       0x03, 0xc4, 0x03, 0x03, 0x2C, 0x7A, 0x2C, 0x7A}, 16, 0},
    {0x60, (uint8_t[]){0x38, 0x0c, 0x3c, 0x3c, 0x38, 0x0b, 0x3c, 0x3c}, 8, 0},
    {0x61, (uint8_t[]){0xb3, 0xc4, 0x3c, 0x3c, 0xb3, 0xc4, 0x3c, 0x3c}, 8, 0},
    {0x62, (uint8_t[]){0xb3, 0xc4, 0x3c, 0x3c, 0xb3, 0xc4, 0x3c, 0x3c}, 8, 0},
    {0x63, (uint8_t[]){0x38, 0x0a, 0x3c, 0x3c, 0x38, 0x09, 0x3c, 0x3c}, 8, 0},
    {0x68, (uint8_t[]){0x77, 0x08, 0x0a, 0x08, 0x09, 0x00, 0x00, 0x18,
                       0x0a, 0x08, 0x09, 0x00, 0x00}, 13, 0},
    {0x69, (uint8_t[]){0x14, 0x22, 0x14, 0x22, 0x44, 0x22, 0x08}, 7, 0},
    {0x6B, (uint8_t[]){0x07}, 1, 0},
    {0xD1, (uint8_t[]){GC9503_GAMMA}, 52, 0},
    {0xD2, (uint8_t[]){GC9503_GAMMA}, 52, 0},
    {0xD3, (uint8_t[]){GC9503_GAMMA}, 52, 0},
    {0xD4, (uint8_t[]){GC9503_GAMMA}, 52, 0},
    {0xD5, (uint8_t[]){GC9503_GAMMA}, 52, 0},
    {0xD6, (uint8_t[]){GC9503_GAMMA}, 52, 0},
    {0x3A, (uint8_t[]){LCD_DCS_COLMOD}, 1, 0},   // 本工程补发：DCS 像素格式
    {0x11, NULL, 0, 120},                        // 退出睡眠
    {0x29, NULL, 0, 20},                         // 显示开启
};

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t gc9503_6_36in_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                        const lcd_touch_pins_t *touch_pins,
                                        esp_lcd_panel_handle_t *out_panel,
                                        esp_lcd_panel_handle_t *out_ctrl,
                                        esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;   // 本屏无触摸
    ESP_RETURN_ON_FALSE(out_panel, ESP_ERR_INVALID_ARG, TAG, "out_panel 为空");

    // 0. 背光脚配置为输出，先关掉（本板 BL 高=亮）
    const gpio_config_t bl_cfg = {
        .pin_bit_mask = 1ULL << pin_bl,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&bl_cfg), TAG, "背光脚配置失败");
    gpio_set_level(pin_bl, 0);

    // 1. 启用 DSI PHY 电源（内部 LDO）
    const esp_ldo_channel_config_t ldo_cfg = {
        .chan_id = MIPI_DSI_PHY_PWR_LDO_CHAN,
        .voltage_mv = MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &s_phy_ldo), TAG, "申请 DSI PHY LDO 失败");

    // 2. 新建 MIPI DSI 总线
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
    ESP_LOGI(TAG, "📡 DSI 已配置为 %d Lane @ %dMbps", LCD_MIPI_DSI_LANE_NUM,
             LCD_MIPI_DSI_LANE_RATE_MBPS);

    // 3. DBI 命令接口（下发 DCS 命令）
    esp_lcd_panel_io_handle_t io = NULL;
    const esp_lcd_dbi_io_config_t dbi_config = {
        .virtual_channel = 0,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG, "新建 DBI IO 失败");

    // 4. DPI 视频时序（厂家前后肩；num_fbs=2 供 lcd_display.c 双帧缓冲防撕裂）
    const esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = DPI_CLK_FREQ_MHZ,
        .in_color_format = LCD_IO_COLOR_FORMAT,
        .out_color_format = LCD_IO_COLOR_FORMAT,
        .num_fbs = 2,
        .video_timing = {
            .h_size = GC9503_6_36IN_DPI_H_RES,   // 每行发 480 像素，见源极偏移说明
            .v_size = GC9503_6_36IN_V_RES,
            .hsync_pulse_width = 8,
            .hsync_back_porch = 20,
            .hsync_front_porch = 20,   // htotal = 528
            .vsync_pulse_width = 2,
            .vsync_back_porch = 20,
            .vsync_front_porch = 32,   // vtotal = 1014
        },
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_dpi(dsi_bus, &dpi_config, &panel), TAG, "新建 DPI 面板失败");

    // 5. 硬复位（高 10ms → 低 10ms → 高 120ms 后再下发命令）
    const gpio_config_t rst_cfg = {
        .pin_bit_mask = 1ULL << pin_rst,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&rst_cfg), TAG, "复位脚配置失败");
    gpio_set_level(pin_rst, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(pin_rst, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(pin_rst, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    // 6. 下发厂家初始化序列（LP 模式，视频流尚未启动）
    for (size_t i = 0; i < sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]); i++) {
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, lcd_init_cmds[i].cmd, lcd_init_cmds[i].data,
                                                      lcd_init_cmds[i].data_bytes),
                            TAG, "下发初始化命令 0x%02X 失败", lcd_init_cmds[i].cmd);
        if (lcd_init_cmds[i].delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(lcd_init_cmds[i].delay_ms));
        }
    }
    ESP_LOGI(TAG, "📜 厂家%s初始化序列下发完成（%u 条，像素格式 0x3A=0x%02X）",
             GC9503_6_36IN_REVERSE_SCAN ? "反扫" : "正扫",
             (unsigned)(sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0])), LCD_DCS_COLMOD);

    // 7. 启动 DPI 视频流
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");
#if GC9503_6_36IN_TEST_PATTERN
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_set_pattern(panel, MIPI_DSI_PATTERN_BAR_VERTICAL), TAG,
                        "开启 DPI 彩条失败");
    ESP_LOGW(TAG, "🧪 已启用 DPI 垂直彩条测试图案（GC9503_6_36IN_TEST_PATTERN=1）");
#endif

    // 8. 开背光
    gpio_set_level(pin_bl, 1);

    *out_panel = panel;
    if (out_ctrl) {
        *out_ctrl = panel;
    }
    if (out_io) {
        *out_io = io;
    }
    ESP_LOGI(TAG, "✅ GC9503(6.36in) MIPI LCD 初始化完成（%dx%d, %s, DPI 每行 %d 像素 @%dMHz≈%dHz）",
             GC9503_6_36IN_H_RES, GC9503_6_36IN_V_RES, GC9503_6_36IN_RGB888 ? "RGB888" : "RGB565",
             GC9503_6_36IN_DPI_H_RES, DPI_CLK_FREQ_MHZ,
             (DPI_CLK_FREQ_MHZ * 1000000) / (LCD_H_TOTAL * LCD_V_TOTAL));
    return ESP_OK;
}

// ------------------------------------------------------------------
// 面板描述（无触摸；开机竖屏，横屏由 BOOT 键(GPIO35)切换，见 rotate_key.c）
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_gc9503_6_36in = {
    .video_id = "gc9503_6_36in",
    .name = "GC9503 6.36in",
    .h_res = GC9503_6_36IN_H_RES,
    .v_res = GC9503_6_36IN_V_RES,
    .dpi_h_res = GC9503_6_36IN_DPI_H_RES,
    .dpi_x_offset = GC9503_6_36IN_DPI_X_OFFSET,
    .color_format = LCD_LV_COLOR_FORMAT,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = gc9503_6_36in_lcd_init,
    .touch_attach = NULL,
};
