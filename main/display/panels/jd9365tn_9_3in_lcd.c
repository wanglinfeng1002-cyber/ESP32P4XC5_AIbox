// -*- coding: utf-8 -*-
// JD9365TN 9.3 寸 600x1600 MIPI-DSI 长条屏（天马 TM093XYKS01-00 / 高信 GX093-I4018E30A-05，
// JD9365TN In-Cell 触摸），
// 自包含为一份 lcd_panel_desc_t。
//
// 初始化序列取自厂家《C_JD9365TN_TM9.3(TM093XYKS01-00)_600x1600_LV_60HZ_4LAN_20250730》，
// 48 条由脚本转换自厂家 SSD2828(JD EVB) 写法（SSD_Number/SSD_CMD/SSD_PAR），未手抄；
// 桥接芯片寄存器（Solomon_REG_WR）与 EVB 电源控制已剔除，复位由本文件 GPIO 时序实现。
//
// ⚠️ 与 JD9365DA/JD9365(10.1 寸) 命令集不同（TN 与 TX 一样用 0xDF 解锁、0xDE 翻页），
//    不能套用 esp_lcd_jd9365 组件（那颗走 0xE0 翻页 + 0x80 设 lane）；本文件直接建
//    DPI 面板，命令经 DSI HAL 以 Generic Write 下发——厂家 SSD2828 配置寄存器
//    B7=0x0159 的 DCS 位为 0，即整段序列都是 Generic 包，与 JD9365TX 一致。
//
// 相对厂家原文的两处必要改动：
//   1. 0xCC 首字节 0x33→0x31：厂家给的是 4 Lane 版，ESP32-P4 硬件只有 2 Lane。
//      （厂家《2lane修改方式》原话"可以改 CCH 33 改 31"，与本仓库 JD9365TX 同解。）
//   2. 0xCF 的厂家长度字段写 0x2E(=45 个参数)，正文实际列了 51 个参数（多出的 6 个是
//      CGO_TCH_LV_KEEP_L/R 与 CGO_VBLK_SEL）；按实际列出的参数发送，与 FL7707N 的
//      0xEA 长度字段不符时的处理一致。
//
// 时序（厂家 JDEVB_*）：600x1600，HSA/HBP/HFP=20/40/20 → htotal 680；
// VSA/VBP/VFP=2/22/200 → vtotal 1824；DOTCLK 74.4192MHz ≈ 60.0Hz。
// P4 的 DPI 时钟取 80MHz（240/3 整数分频）；为保住面板标称行时间 9.137µs，把多出的
// 51px 全部加进 HFP（20→71），htotal 731、vtotal 不动 → 80e6/(731×1824) ≈ 60.0Hz。
// 2 Lane 750Mbps ≥ 80MHz×16bpp/2 = 640Mbps，突发模式够用。
//
// 2026-10-19 在 ESP32-P4 v3.2 板卡实机验证：RGB565 突发模式、默认 LP 设置下显示正常，
// 触摸方向正确。若换板后出现行相位错位/画面水平回卷，先试 dpi_config.flags.disable_lp = true
// （GX610 与 JD9365TX 都靠这一项对齐厂家的连续 HS 视频模式）。

#include "jd9365tn_9_3in_lcd.h"

#include <string.h>

#include <inttypes.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/mipi_dsi_hal.h"
#include "lvgl.h"

#include "lcd_panel.h"
#include "touch_recovery.h"

static const char *TAG = "jd9365tn_9_3in";

// ============ MIPI DSI / DPI 参数 ============
#define LCD_MIPI_DSI_LANE_NUM           2      // P4 硬件上限（对应 0xCC=0x31）
#define LCD_MIPI_DSI_LANE_RATE_MBPS     750    // 需 >= 80MHz x 16bpp / 2 = 640Mbps
#define DPI_CLK_FREQ_MHZ                80     // 240/3 整除

// 视频时序：厂家前后肩原值，只把 HFP 由 20 补到 71 以保住行时间（见文件头说明）
#define LCD_HSYNC_PULSE_WIDTH           20
#define LCD_HSYNC_BACK_PORCH            40
#define LCD_HSYNC_FRONT_PORCH           71     // htotal = 600+20+40+71 = 731
#define LCD_VSYNC_PULSE_WIDTH           2
#define LCD_VSYNC_BACK_PORCH            22
#define LCD_VSYNC_FRONT_PORCH           200    // vtotal = 1600+2+22+200 = 1824
#define LCD_H_TOTAL                     (JD9365TN_9_3IN_H_RES + LCD_HSYNC_PULSE_WIDTH + \
                                         LCD_HSYNC_BACK_PORCH + LCD_HSYNC_FRONT_PORCH)
#define LCD_V_TOTAL                     (JD9365TN_9_3IN_V_RES + LCD_VSYNC_PULSE_WIDTH + \
                                         LCD_VSYNC_BACK_PORCH + LCD_VSYNC_FRONT_PORCH)

#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

// 最长一条是 0xD4（87 个参数 + 命令字 = 88 字节）
#define JD9365TN_MAX_GENERIC_PAYLOAD    128

static esp_ldo_channel_handle_t s_phy_ldo = NULL;

// ESP-IDF v5.5.4 没有公开 Generic Long Write 的 esp_lcd API，只在 HAL 层提供发送函数；
// 同时 esp_lcd_dsi_bus_handle_t 是不透明句柄。这里按 v5.5.4 的私有对象前缀取出 HAL，
// 升级 IDF 时必须重新核对 components/esp_lcd/dsi/mipi_dsi_priv.h 的布局（v5.5.5 与 v6.1 已核对：6.1 仅在 hal 之后追加 PHY 时钟字段，前缀未变）。
typedef struct {
    int bus_id;
    mipi_dsi_hal_context_t hal;
} jd9365tn_idf_5_5_dsi_bus_prefix_t;

static mipi_dsi_hal_context_t *jd9365tn_get_dsi_hal(esp_lcd_dsi_bus_handle_t dsi_bus)
{
    return &((jd9365tn_idf_5_5_dsi_bus_prefix_t *)dsi_bus)->hal;
}

static esp_err_t jd9365tn_generic_long_write(esp_lcd_dsi_bus_handle_t dsi_bus,
                                             uint8_t cmd, const uint8_t *data,
                                             size_t data_bytes)
{
    uint8_t payload[JD9365TN_MAX_GENERIC_PAYLOAD] = {cmd};
    ESP_RETURN_ON_FALSE(data_bytes + 1 <= sizeof(payload), ESP_ERR_INVALID_SIZE, TAG,
                        "Generic Long Write 载荷过长：%u 字节", (unsigned)(data_bytes + 1));
    memcpy(payload + 1, data, data_bytes);
    mipi_dsi_hal_host_gen_write_long_packet(jd9365tn_get_dsi_hal(dsi_bus), 0,
                                            MIPI_DSI_DT_GENERIC_LONG_WRITE,
                                            payload, data_bytes + 1);
    return ESP_OK;
}

static void jd9365tn_generic_short_write_command(esp_lcd_dsi_bus_handle_t dsi_bus,
                                                 uint8_t cmd)
{
    mipi_dsi_hal_host_gen_write_short_packet(jd9365tn_get_dsi_hal(dsi_bus), 0,
                                             MIPI_DSI_DT_GENERIC_SHORT_WRITE_1, cmd);
}

// 一条初始化命令：命令字 + 参数 + 参数字节数 + 之后的延时(ms)
typedef struct {
    uint8_t cmd;
    const uint8_t *data;
    size_t data_bytes;
    unsigned int delay_ms;
} jd9365tn_init_cmd_t;

// ------------------------------------------------------------------
// 厂家初始化序列（48 条，脚本转换自厂家代码，勿凭直觉改）
//   0xCC 已按 2 Lane 改为 0x31；0xCF 按正文实际的 51 个参数发送。
// ------------------------------------------------------------------
static const jd9365tn_init_cmd_t lcd_init_cmds[] = {
    {0xDF, (uint8_t[]){0x90, 0x69, 0xF9}, 3, 1},
    {0xDE, (uint8_t[]){0x00}, 1, 0},
    {0xB3, (uint8_t[]){0x00, 0x00, 0x95, 0x00, 0x64, 0x1E, 0x00, 0x00, 0x00, 0x00, 0x50, 0x50, 0x3C, 0x3C, 0x11, 0x55,
                       0x46, 0x46, 0x3C, 0x3C, 0x00}, 21, 1},
    {0xBB, (uint8_t[]){0x0F, 0x22, 0x43, 0x78, 0x46, 0x44, 0x44}, 7, 1},
    {0xBC, (uint8_t[]){0x2E, 0x80, 0x84}, 3, 1},
    {0xBD, (uint8_t[]){0x00, 0x77, 0x00}, 3, 1},
    {0xBF, (uint8_t[]){0x6E, 0x46, 0x33, 0xC3}, 4, 1},
    {0xC0, (uint8_t[]){0x01, 0xAD, 0x01, 0xAD}, 4, 1},
    {0xC3, (uint8_t[]){0x3B, 0x01, 0x00, 0x03, 0x09, 0x09, 0x5A, 0x07, 0x5D, 0x07, 0x5D, 0x01, 0x54, 0x01, 0x54, 0x01,
                       0x54, 0x07, 0x0B, 0x07, 0x0D, 0x07, 0x0D, 0x07, 0x0D}, 25, 1},
    {0xC4, (uint8_t[]){0x01, 0x02, 0x03, 0x09, 0x09, 0x5A, 0x07, 0x5D, 0x07, 0x5D, 0x01, 0x54, 0x01, 0x54, 0x01, 0x54,
                       0x07, 0x0B, 0x07, 0x0D, 0x07, 0x0D, 0x07, 0x0D}, 24, 1},
    {0xC5, (uint8_t[]){0x03, 0x03, 0x09, 0x09, 0x5A, 0x07, 0x5D, 0x07, 0x5D, 0x01, 0x54, 0x01, 0x54, 0x01, 0x54, 0x07,
                       0x0B, 0x07, 0x0D, 0x07, 0x0D, 0x07, 0x0D}, 23, 1},
    {0xC6, (uint8_t[]){0x00, 0x60, 0x00, 0xC8, 0x00, 0x17, 0x28, 0x82, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
                       0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x01}, 23, 1},
    {0xC8, (uint8_t[]){0x32, 0x20, 0x96}, 3, 1},
    {0xCB, (uint8_t[]){0x7F, 0x79, 0x74, 0x6B, 0x64, 0x63, 0x59, 0x5F, 0x4B, 0x62, 0x5C, 0x58, 0x70, 0x59, 0x59, 0x46,
                       0x3C, 0x2C, 0x17, 0x0D, 0x08, 0x7F, 0x79, 0x74, 0x6B, 0x64, 0x63, 0x59, 0x5F, 0x4B, 0x62, 0x5C,
                       0x58, 0x70, 0x59, 0x59, 0x46, 0x3C, 0x2C, 0x17, 0x0D, 0x08}, 42, 1},
    {0xCC, (uint8_t[]){0x31}, 1, 1},
    {0xCD, (uint8_t[]){0x08, 0x08}, 2, 1},
    {0xCE, (uint8_t[]){0x00, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C,
                       0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C}, 23, 1},
    {0xCF, (uint8_t[]){0x00, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30,
                       0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0xFF, 0xFF, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00,
                       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xBF,
                       0xFF, 0xFF, 0x3F}, 51, 1},
    {0xD0, (uint8_t[]){0x00, 0x1F, 0x1E, 0x15, 0x15, 0x00, 0x1F, 0x0A, 0x08, 0x06, 0x04, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F,
                       0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 29, 1},
    {0xD1, (uint8_t[]){0x00, 0x1F, 0x1E, 0x16, 0x16, 0x01, 0x1F, 0x0B, 0x09, 0x07, 0x05, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F,
                       0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 29, 1},
    {0xD2, (uint8_t[]){0x00, 0x1E, 0x1F, 0x16, 0x16, 0x01, 0x1F, 0x05, 0x07, 0x09, 0x0B, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F,
                       0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 29, 1},
    {0xD3, (uint8_t[]){0x00, 0x1E, 0x1F, 0x15, 0x15, 0x00, 0x1F, 0x04, 0x06, 0x08, 0x0A, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F,
                       0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 29, 1},
    {0xD4, (uint8_t[]){0x00, 0xA0, 0x0A, 0x00, 0x0C, 0x00, 0x0E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                       0x00, 0x04, 0x04, 0x04, 0x00, 0x83, 0x06, 0x58, 0x06, 0x5A, 0x06, 0x5C, 0x06, 0x5E, 0x06, 0x60,
                       0x06, 0x62, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xE6, 0x58, 0x06, 0x58,
                       0x04, 0x04, 0x00, 0x80, 0x03, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
                       0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40,
                       0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00}, 87, 1},
    {0xD5, (uint8_t[]){0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xE0, 0x00, 0x00, 0x00, 0x07, 0x32, 0x5A,
                       0x00, 0x0A, 0x3B, 0x00, 0x00, 0x07, 0x20, 0x74, 0x00, 0x10, 0x04, 0x08, 0x00, 0x71, 0x20, 0x04,
                       0x10, 0x04, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x1F,
                       0xFF, 0x00, 0x00, 0x00, 0x1F, 0xFF, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 61, 1},
    {0xD6, (uint8_t[]){0x00, 0x55, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46, 0x46, 0x46, 0x46, 0x00, 0x00, 0x00, 0x00}, 16, 1},
    {0xD7, (uint8_t[]){0x00, 0x3A, 0x3A, 0x3A, 0x3A, 0x3A, 0x3A, 0x3A, 0x3A, 0x3A, 0x3A, 0x3A, 0x3A, 0x3E, 0x34, 0x3A,
                       0x3A}, 17, 1},
    {0xDE, (uint8_t[]){0x01}, 1, 0},
    {0xB9, (uint8_t[]){0x00, 0xFF, 0xFF, 0x04}, 4, 1},
    {0xC7, (uint8_t[]){0x1F, 0x14, 0x0E}, 3, 1},
    {0xDE, (uint8_t[]){0x02}, 1, 0},
    {0xB3, (uint8_t[]){0x00, 0xA8}, 2, 1},
    {0xBB, (uint8_t[]){0x00, 0x7D, 0x7C, 0x00, 0x00, 0x00, 0xC0, 0x41, 0x40, 0x43, 0x04}, 11, 1},
    {0xBD, (uint8_t[]){0x1B}, 1, 1},
    {0xC1, (uint8_t[]){0x05, 0x40, 0x00, 0x02, 0x02, 0x02, 0x02, 0x7F, 0x00, 0x00}, 10, 1},
    {0xC2, (uint8_t[]){0x02, 0x42, 0x50, 0x00, 0x02, 0xE4, 0x61, 0x73, 0xF9, 0x08}, 10, 1},
    {0xC3, (uint8_t[]){0x20, 0xFF}, 2, 1},
    {0xC4, (uint8_t[]){0x00, 0x11, 0x07, 0x00, 0x10, 0x01, 0x08}, 7, 1},
    {0xC6, (uint8_t[]){0x4A, 0x00}, 2, 1},
    {0xCD, (uint8_t[]){0x14, 0x64, 0x11, 0x40}, 4, 1},
    {0xE5, (uint8_t[]){0x00, 0x90, 0x90, 0x02, 0x18, 0x60, 0x18, 0x60, 0x09, 0x04, 0x00, 0xC7, 0x01, 0x28, 0x04, 0x00,
                       0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x07}, 24, 1},
    {0xE6, (uint8_t[]){0x10, 0x09, 0xA5, 0x00, 0x00, 0x00, 0x00}, 7, 1},
    {0xEC, (uint8_t[]){0x07, 0x07, 0x40, 0x00, 0x22, 0x02, 0x00, 0xFF, 0x08, 0x7C, 0x00, 0x00, 0x00, 0x00}, 14, 1},
    {0xDE, (uint8_t[]){0x03}, 1, 0},
    {0xD1, (uint8_t[]){0x00, 0x00, 0x21, 0xFF, 0x00}, 5, 1},
    {0xDE, (uint8_t[]){0x00}, 1, 0},
    {0x35, NULL, 0, 30},
    {0x11, NULL, 0, 120},
    {0x29, NULL, 0, 50},
};

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t jd9365tn_9_3in_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                         const lcd_touch_pins_t *touch_pins,
                                         esp_lcd_panel_handle_t *out_panel,
                                         esp_lcd_panel_handle_t *out_ctrl,
                                         esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;   // 触摸在 touch_attach 里创建（共享复位已在本函数完成）
    ESP_RETURN_ON_FALSE(out_panel, ESP_ERR_INVALID_ARG, TAG, "out_panel 为空");

    // 0. 背光先关，等面板初始化完再开，避免上电花屏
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
    ESP_LOGI(TAG, "⚡ MIPI DSI PHY 电源已启用（LDO ch%d, %dmV）",
             MIPI_DSI_PHY_PWR_LDO_CHAN, MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV);

    // 2. DSI 总线
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    const esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = LCD_MIPI_DSI_LANE_NUM,
        // 0 = 由 IDF 按芯片版本自选：MIPI_DSI_PHY_CLK_SRC_DEFAULT 是 PLL_F20M，仅 P4 <v3.0
        // 可用，v3.x 上建总线即 abort。适配 ESP-IDF v5.5.5，升级时复核该回退逻辑。
        .phy_clk_src = 0,
        .lane_bit_rate_mbps = LCD_MIPI_DSI_LANE_RATE_MBPS,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus), TAG, "新建 DSI 总线失败");
    ESP_LOGI(TAG, "📡 DSI 已配置为 %d Lane @ %dMbps", LCD_MIPI_DSI_LANE_NUM,
             LCD_MIPI_DSI_LANE_RATE_MBPS);

    // 3. DBI 命令接口（本屏初始化走 Generic Write，DBI 口仅用于回读与上层兼容）
    esp_lcd_panel_io_handle_t io = NULL;
    const esp_lcd_dbi_io_config_t dbi_config = {
        .virtual_channel = 0,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG, "新建 DBI IO 失败");

    // 4. DPI 视频时序（厂家前后肩，HFP 补到 71 保住行时间，见文件头）
    const esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = DPI_CLK_FREQ_MHZ,
        // ESP32-P4 v1.x 的 DSI bridge 输入/输出共用像素格式字段，本工程统一走
        // LVGL / framebuffer / DSI 全链路 RGB565。
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
        .num_fbs = 2,
        .video_timing = {
            .h_size = JD9365TN_9_3IN_H_RES,
            .v_size = JD9365TN_9_3IN_V_RES,
            .hsync_pulse_width = LCD_HSYNC_PULSE_WIDTH,
            .hsync_back_porch  = LCD_HSYNC_BACK_PORCH,
            .hsync_front_porch = LCD_HSYNC_FRONT_PORCH,
            .vsync_pulse_width = LCD_VSYNC_PULSE_WIDTH,
            .vsync_back_porch  = LCD_VSYNC_BACK_PORCH,
            .vsync_front_porch = LCD_VSYNC_FRONT_PORCH,
        },
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_dpi(dsi_bus, &dpi_config, &panel), TAG, "新建 DPI 面板失败");

    // 5. 硬复位（厂家 JDEVB_HWRST(10) + 10ms，这里留足余量）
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
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(pin_rst, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    // 6. 下发厂家初始化序列（LP 模式，视频流尚未启动）
    for (size_t i = 0; i < sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]); i++) {
        if (lcd_init_cmds[i].data_bytes) {
            ESP_RETURN_ON_ERROR(jd9365tn_generic_long_write(dsi_bus, lcd_init_cmds[i].cmd,
                                                            lcd_init_cmds[i].data,
                                                            lcd_init_cmds[i].data_bytes),
                                TAG, "Generic Long Write 命令 0x%02X 失败", lcd_init_cmds[i].cmd);
        } else {
            jd9365tn_generic_short_write_command(dsi_bus, lcd_init_cmds[i].cmd);
        }
        if (lcd_init_cmds[i].delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(lcd_init_cmds[i].delay_ms));
        }
    }
    ESP_LOGI(TAG, "📜 厂家 Generic Write 初始化序列下发完成（%u 条，Page 0 / CC=0x31 即 2 Lane）",
             (unsigned)(sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0])));

    // 7. 启动 DPI 视频流
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");

    // 8. 开背光
    gpio_set_level(pin_bl, 1);

    *out_panel = panel;
    if (out_ctrl) {
        *out_ctrl = panel;
    }
    if (out_io) {
        *out_io = io;
    }
    ESP_LOGI(TAG, "✅ JD9365TN(9.3in TM093XYKS01-00) MIPI LCD 初始化完成（%dx%d, RGB565, DPI %dMHz≈%dHz）",
             JD9365TN_9_3IN_H_RES, JD9365TN_9_3IN_V_RES, DPI_CLK_FREQ_MHZ,
             (DPI_CLK_FREQ_MHZ * 1000000) / (LCD_H_TOTAL * LCD_V_TOTAL));
    return ESP_OK;
}

// ------------------------------------------------------------------
// JD9365TN In-Cell 触摸（Jadard 协议，I2C 0x68）
//
// 数据手册只给出 I2C 地址 0x68 与 TCH_ATTN 低有效，没有寄存器表。实现按同族已验证的
// JD9365TX（本仓库）与 JD9366T（厂家 Linux 驱动）归纳：
//   - 0x4xxxxxxx 硬件寄存器走 BackDoor：F2 AA 55 0F F0 68 进入，F3+32 位大端地址+03
//     后 repeated start 读回，F2 AA 88 00 00 00 退出；芯片 ID 在 0x40008076（小端 16 位）；
//   - ERAM 首字为 section 就绪标志 0xA55A，其后 DSRAM/ESRAM 两张表（每项 8 字节小端
//     地址/长度）给出坐标报点地址/长度与 FW_CFG（触摸分辨率）；
//   - 报点：[0] 点数，[3] 起每点 5 字节 X/Y 大端 16 位 + 面积，越界或 0xFFFF 为无效。
// SRAM 读法与 ERAM 基址两颗参考芯片不同（TX：裸地址 + STOP 读、基址 0x20011000；
// 9366T：BackDoor F3、基址 0x20021000），启动时逐一探测并打印结果。
// 2026-10-19 实测：芯片 ID 0x9069，BackDoor-03 读到基址 0x20011000 的就绪标志，报点 0x20011120 /
// 60 字节，固件分辨率 600x1600、通道 18x32，section 表有效（未走经验值兜底）。
// ------------------------------------------------------------------
#define TP_I2C_PORT             I2C_NUM_0
#define TP_ADDR                 0x68
#define TP_I2C_HZ               200000          // JD9365TX 厂家建议 100K/200K
#define TP_I2C_TIMEOUT_MS       50
#define TP_REG_CHIP_ID          0x40008076u
#define TP_REG_SOC_RESET        0x40008004u     // 写 0xA5 复位触摸 SoC
#define TP_REG_POR_INIT         0x40008081u     // 写 0x00 清 POR
#define TP_SECTION_READY        0xA55A
#define TP_DSRAM_MAX_NUM        25              // 同 JD9366T：DSRAM 表最多 25 项
#define TP_REPORT_FALLBACK_OFS  0x120           // 两颗参考芯片的报点地址均为 ERAM 基址 + 0x120
#define TP_REPORT_FALLBACK_LEN  60
#define TP_REPORT_MAX           128
#define TP_FINGER_BYTES         5
#define TP_COORD_OFFSET         3
#define TP_MAX_FINGERS          10

// 🧪 1 = 打印前 20 帧原始报点与映射坐标（2026-10-19 实测固件分辨率 600x1600 与显示一致，方向正确）
#ifndef JD9365TN_TOUCH_DUMP
#define JD9365TN_TOUCH_DUMP     0
#endif

typedef enum {
    TP_SRAM_BACKDOOR_03,   // JD9366T 厂家驱动：BackDoor F3 … 03
    TP_SRAM_BACKDOOR_01,   // JD9365TX 抓包：0x2 空间尾字节 0x01
    TP_SRAM_RAW,           // JD9365TX RTOS 参考：裸 4 字节地址 → STOP → 50µs → 读
} tp_sram_mode_t;

typedef struct {
    uint16_t x;
    uint16_t y;
} tp_point_t;

static i2c_master_bus_handle_t s_tp_bus = NULL;
static i2c_master_dev_handle_t s_tp_dev = NULL;
static TaskHandle_t s_tp_task = NULL;
static lv_indev_t *s_tp_indev = NULL;
static gpio_num_t s_tp_int_pin = GPIO_NUM_NC;
static portMUX_TYPE s_tp_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_tp_pressed = false;
static tp_point_t s_tp_cache = {0};
static tp_sram_mode_t s_tp_sram_mode = TP_SRAM_BACKDOOR_03;
static uint32_t s_tp_report_addr = 0;
static uint16_t s_tp_report_len = 0;
static uint16_t s_tp_native_x = JD9365TN_9_3IN_H_RES;
static uint16_t s_tp_native_y = JD9365TN_9_3IN_V_RES;
static bool s_tp_swap_xy = false;
static uint32_t s_tp_err_count = 0;
#if JD9365TN_TOUCH_DUMP
static uint32_t s_tp_frame_log_count = 0;   // 仅原始报点打印用
#endif

static const char *jd9365tn_tp_mode_name(tp_sram_mode_t m)
{
    return m == TP_SRAM_BACKDOOR_03 ? "BackDoor-03" : m == TP_SRAM_BACKDOOR_01 ? "BackDoor-01" : "裸地址读";
}

static esp_err_t jd9365tn_tp_backdoor(bool enter)
{
    static const uint8_t enter_cmd[] = {0xF2, 0xAA, 0x55, 0x0F, 0xF0, 0x68};
    static const uint8_t exit_cmd[] = {0xF2, 0xAA, 0x88, 0x00, 0x00, 0x00};
    return i2c_master_transmit(s_tp_dev, enter ? enter_cmd : exit_cmd, sizeof(enter_cmd), TP_I2C_TIMEOUT_MS);
}

static esp_err_t jd9365tn_tp_backdoor_read(uint32_t addr, uint8_t opt, uint8_t *data, size_t len)
{
    const uint8_t cmd[] = {0xF3, (uint8_t)(addr >> 24), (uint8_t)(addr >> 16),
                           (uint8_t)(addr >> 8), (uint8_t)addr, opt};
    esp_err_t ret = jd9365tn_tp_backdoor(true);
    if (ret == ESP_OK) {
        ret = i2c_master_transmit_receive(s_tp_dev, cmd, sizeof(cmd), data, len, TP_I2C_TIMEOUT_MS);
    }
    const esp_err_t ex = jd9365tn_tp_backdoor(false);
    return ret != ESP_OK ? ret : ex;
}

static esp_err_t jd9365tn_tp_sram_read(tp_sram_mode_t mode, uint32_t addr, uint8_t *data, size_t len)
{
    if (mode == TP_SRAM_RAW) {
        const uint8_t a[4] = {(uint8_t)(addr >> 24), (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr};
        ESP_RETURN_ON_ERROR(i2c_master_transmit(s_tp_dev, a, sizeof(a), TP_I2C_TIMEOUT_MS), TAG,
                            "发送触摸 SRAM 地址失败");
        esp_rom_delay_us(50);
        return i2c_master_receive(s_tp_dev, data, len, TP_I2C_TIMEOUT_MS);
    }
    return jd9365tn_tp_backdoor_read(addr, mode == TP_SRAM_BACKDOOR_01 ? 0x01 : 0x03, data, len);
}

static esp_err_t jd9365tn_tp_reg_write_u8(uint32_t addr, uint8_t value)
{
    const uint8_t cmd[] = {0xF2, (uint8_t)(addr >> 24), (uint8_t)(addr >> 16),
                           (uint8_t)(addr >> 8), (uint8_t)addr, 0x03, value};
    esp_err_t ret = jd9365tn_tp_backdoor(true);
    if (ret == ESP_OK) {
        ret = i2c_master_transmit(s_tp_dev, cmd, sizeof(cmd), TP_I2C_TIMEOUT_MS);
    }
    const esp_err_t ex = jd9365tn_tp_backdoor(false);
    return ret != ESP_OK ? ret : ex;
}

static inline uint32_t jd9365tn_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// 在候选 ERAM 基址 × SRAM 读法中找 section 就绪标志，找到后取报点地址与分辨率
static esp_err_t jd9365tn_tp_discover(void)
{
    static const uint32_t bases[] = {0x20011000u, 0x20021000u};
    static const tp_sram_mode_t modes[] = {TP_SRAM_BACKDOOR_03, TP_SRAM_RAW, TP_SRAM_BACKDOOR_01};
    uint32_t base = 0;
    for (size_t m = 0; m < sizeof(modes) / sizeof(modes[0]) && !base; m++) {
        for (size_t b = 0; b < sizeof(bases) / sizeof(bases[0]); b++) {
            uint8_t rd[2] = {0};
            const esp_err_t ret = jd9365tn_tp_sram_read(modes[m], bases[b], rd, sizeof(rd));
            ESP_LOGI(TAG, "🔍 探测 %s @0x%08" PRIX32 "：%s 读到 %02X %02X", jd9365tn_tp_mode_name(modes[m]),
                     bases[b], esp_err_to_name(ret), rd[0], rd[1]);
            if (ret == ESP_OK && (uint16_t)(rd[0] | (rd[1] << 8)) == TP_SECTION_READY) {
                s_tp_sram_mode = modes[m];
                base = bases[b];
                break;
            }
        }
    }
    if (!base) {
        return ESP_ERR_NOT_FOUND;
    }

    // ESRAM 表第 1 项为坐标报点；表项异常时退回「基址 + 0x120」经验值
    const uint32_t esram_info = base + 4 + TP_DSRAM_MAX_NUM * 8 + 4;
    uint8_t esram[16] = {0};
    uint32_t addr = 0, len = 0;
    if (jd9365tn_tp_sram_read(s_tp_sram_mode, esram_info, esram, sizeof(esram)) == ESP_OK) {
        addr = jd9365tn_le32(&esram[8]);
        len = jd9365tn_le32(&esram[12]);
    }
    if (addr < base || addr >= base + 0x1000 || len < TP_COORD_OFFSET + TP_FINGER_BYTES || len > TP_REPORT_MAX) {
        ESP_LOGW(TAG, "⚠️ ESRAM 表项异常（0x%08" PRIX32 " / %" PRIu32 "），报点按基址+0x%X、%d 字节",
                 addr, len, TP_REPORT_FALLBACK_OFS, TP_REPORT_FALLBACK_LEN);
        addr = base + TP_REPORT_FALLBACK_OFS;
        len = TP_REPORT_FALLBACK_LEN;
    }
    s_tp_report_addr = addr;
    s_tp_report_len = (uint16_t)len;

    uint8_t dsram[16] = {0};
    uint8_t cfg[6] = {0};
    if (jd9365tn_tp_sram_read(s_tp_sram_mode, base + 4, dsram, sizeof(dsram)) == ESP_OK &&
        jd9365tn_tp_sram_read(s_tp_sram_mode, jd9365tn_le32(&dsram[8]), cfg, sizeof(cfg)) == ESP_OK) {
        const uint16_t nx = (uint16_t)(cfg[0] | (cfg[1] << 8));
        const uint16_t ny = (uint16_t)(cfg[2] | (cfg[3] << 8));
        ESP_LOGI(TAG, "📐 触摸固件分辨率 %ux%u，通道 %ux%u", nx, ny, cfg[4], cfg[5]);
        if (nx > 0 && ny > 0 && nx < 8192 && ny < 8192) {
            s_tp_native_x = nx;
            s_tp_native_y = ny;
        }
    } else {
        ESP_LOGW(TAG, "⚠️ 读取触摸 FW_CFG 失败，按显示分辨率映射");
    }
    // 固件坐标系为横向（X 长边）而显示为竖屏时交换 XY
    s_tp_swap_xy = (s_tp_native_x > s_tp_native_y) != (JD9365TN_9_3IN_H_RES > JD9365TN_9_3IN_V_RES);
    ESP_LOGI(TAG, "📍 触摸 %s，ERAM 基址 0x%08" PRIX32 "，报点 0x%08" PRIX32 " / %u 字节%s",
             jd9365tn_tp_mode_name(s_tp_sram_mode), base, s_tp_report_addr, s_tp_report_len,
             s_tp_swap_xy ? "，XY 交换" : "");
    return ESP_OK;
}

static uint16_t jd9365tn_scale_axis(uint16_t raw, uint16_t native, uint16_t display)
{
    uint32_t v = (native == 0 || native == display) ? raw : ((uint32_t)raw * display) / native;
    return (uint16_t)(v < display ? v : display - 1);
}

static void IRAM_ATTR jd9365tn_tp_isr(void *arg)
{
    (void)arg;
    BaseType_t hp = pdFALSE;
    if (s_tp_task) {
        vTaskNotifyGiveFromISR(s_tp_task, &hp);
    }
    if (hp == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

static void jd9365tn_tp_task(void *arg)
{
    (void)arg;
    lcd_touch_recovery_t recovery = {0};
    uint8_t buf[TP_REPORT_MAX];
    const int max_fingers = LV_MIN(TP_MAX_FINGERS, (s_tp_report_len - TP_COORD_OFFSET) / TP_FINGER_BYTES);
    while (1) {
        // 正常由下降沿唤醒；100ms 超时仅在 INT 仍为低时兜底读一次，防止漏沿后卡在按下
        const bool by_int = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100)) > 0;
        if (lcd_touch_recovery_expired(&recovery)) {
            portENTER_CRITICAL(&s_tp_lock);
            s_tp_pressed = false;
            portEXIT_CRITICAL(&s_tp_lock);
            if (s_tp_indev && lvgl_port_lock(0)) {
                lv_indev_read(s_tp_indev);
                lvgl_port_unlock();
            }
        }
        if (!by_int && gpio_get_level(s_tp_int_pin) != 0) {
            continue;
        }

        const esp_err_t rd = jd9365tn_tp_sram_read(s_tp_sram_mode, s_tp_report_addr, buf, s_tp_report_len);
        if (rd != ESP_OK) {
            lcd_touch_recovery_mark_error(&recovery);
            if (++s_tp_err_count <= 5) {
                ESP_LOGW(TAG, "⚠️ 读取触摸报点失败（%lu/5）：%s，INT=%d", (unsigned long)s_tp_err_count,
                         esp_err_to_name(rd), gpio_get_level(s_tp_int_pin));
            }
            continue;
        }

        // 同厂家 jadard_err_ctrl：整帧全 0 或全 0xFF 视为无效帧
        bool all00 = true, allff = true;
        for (int i = 0; i < s_tp_report_len; i++) {
            all00 &= (buf[i] == 0x00);
            allff &= (buf[i] == 0xFF);
        }
        if (all00 || allff) {
            lcd_touch_recovery_mark_error(&recovery);
            continue;
        }

        // LVGL 指针设备是单指针模型，只取第一个有效触点
        bool pressed = false;
        uint16_t raw_x = 0, raw_y = 0;
        int count = 0;
        for (int i = 0; i < max_fingers; i++) {
            const uint8_t *p = &buf[TP_COORD_OFFSET + i * TP_FINGER_BYTES];
            const uint16_t x = (uint16_t)((p[0] << 8) | p[1]);
            const uint16_t y = (uint16_t)((p[2] << 8) | p[3]);
            if (x > s_tp_native_x || y > s_tp_native_y) {
                continue;   // 0xFFFF 或越界：该点无效
            }
            if (count++ == 0) {
                raw_x = x;
                raw_y = y;
                pressed = true;
            }
        }
        const uint16_t dx = s_tp_swap_xy ? raw_y : raw_x;
        const uint16_t dy = s_tp_swap_xy ? raw_x : raw_y;
        const uint16_t nx = s_tp_swap_xy ? s_tp_native_y : s_tp_native_x;
        const uint16_t ny = s_tp_swap_xy ? s_tp_native_x : s_tp_native_y;
        const tp_point_t pt = {
            .x = jd9365tn_scale_axis(dx, nx, JD9365TN_9_3IN_H_RES),
            .y = jd9365tn_scale_axis(dy, ny, JD9365TN_9_3IN_V_RES),
        };

#if JD9365TN_TOUCH_DUMP
        if (s_tp_frame_log_count < 20) {
            ++s_tp_frame_log_count;
            ESP_LOGI(TAG, "🔍 触摸帧 %lu：点数=%u 有效=%d raw=(%u,%u) 映射=(%u,%u) 头=%02X %02X %02X",
                     (unsigned long)s_tp_frame_log_count, buf[0], count, raw_x, raw_y, pt.x, pt.y,
                     buf[0], buf[1], buf[2]);
        }
#endif

        lcd_touch_recovery_mark_valid(&recovery);
        portENTER_CRITICAL(&s_tp_lock);
        s_tp_pressed = pressed;
        if (pressed) {
            s_tp_cache = pt;
        }
        portEXIT_CRITICAL(&s_tp_lock);

        if (s_tp_indev && lvgl_port_lock(0)) {
            lv_indev_read(s_tp_indev);
            lvgl_port_unlock();
        }
    }
}

// LVGL 读回调：只取缓存，不碰 I2C
static void jd9365tn_tp_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    portENTER_CRITICAL(&s_tp_lock);
    const bool pressed = s_tp_pressed;
    const tp_point_t p = s_tp_cache;
    portEXIT_CRITICAL(&s_tp_lock);

    data->point.x = p.x;
    data->point.y = p.y;
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void jd9365tn_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                                  uint32_t h_res, uint32_t v_res)
{
    (void)h_res;
    (void)v_res;
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = TP_I2C_PORT,
        .sda_io_num = pins->sda,
        .scl_io_num = pins->scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    if (i2c_new_master_bus(&bus_cfg, &s_tp_bus) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 触摸 I2C 总线创建失败（SDA=%d/SCL=%d）", pins->sda, pins->scl);
        return;
    }

    // 全总线扫描（仅 probe，不写数据），便于确认接线与地址
    int found = 0;
    for (uint8_t a = 0x08; a <= 0x77; a++) {
        if (i2c_master_probe(s_tp_bus, a, 30) == ESP_OK) {
            ESP_LOGI(TAG, "🔍 I2C 应答 0x%02X%s", a,
                     a == TP_ADDR ? "（Jadard 触摸）" : a == 0x34 ? "（AXP2101 PMIC，勿写）" : "");
            found++;
        }
    }
    ESP_LOGI(TAG, "🔍 SDA=%d/SCL=%d 共 %d 个地址应答", pins->sda, pins->scl, found);

    // 只认 0x68：同总线的 AXP2101(0x34) 被误写可能切断整板供电
    if (i2c_master_probe(s_tp_bus, TP_ADDR, 100) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 触摸 0x%02X 无应答，跳过触摸（显示不受影响）；请查触摸座接线", TP_ADDR);
        goto err_release_i2c;
    }
    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = TP_ADDR,
        .scl_speed_hz = TP_I2C_HZ,
    };
    if (i2c_master_bus_add_device(s_tp_bus, &dev_cfg, &s_tp_dev) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 触摸 I2C 设备挂载失败");
        goto err_release_i2c;
    }

    uint8_t id[2] = {0};
    const esp_err_t id_ret = jd9365tn_tp_backdoor_read(TP_REG_CHIP_ID, 0x03, id, sizeof(id));
    ESP_LOGI(TAG, "🔍 触摸芯片 ID：%s 0x%04X", esp_err_to_name(id_ret), (unsigned)(id[0] | (id[1] << 8)));

    // section 未就绪时按厂家 SoftReset 流程复位触摸 SoC（不碰共享复位脚）后再探测一轮
    if (jd9365tn_tp_discover() != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 未找到触摸 section 就绪标志，执行触摸 SoC 软复位后重试");
        jd9365tn_tp_reg_write_u8(TP_REG_SOC_RESET, 0xA5);
        vTaskDelay(pdMS_TO_TICKS(100));
        jd9365tn_tp_reg_write_u8(TP_REG_POR_INIT, 0x00);
        vTaskDelay(pdMS_TO_TICKS(200));
        if (jd9365tn_tp_discover() != ESP_OK) {
            ESP_LOGW(TAG, "⚠️ 触摸固件信息不可用，跳过触摸（显示不受影响）");
            goto err_release_i2c;
        }
    }

    // INT 低有效，下降沿触发
    s_tp_int_pin = pins->irq;
    const gpio_config_t int_cfg = {
        .pin_bit_mask = 1ULL << pins->irq,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    if (gpio_config(&int_cfg) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 触摸中断脚 IO%d 配置失败", pins->irq);
        goto err_release_i2c;
    }
    gpio_install_isr_service(0);   // 已安装则返回 INVALID_STATE，忽略
    if (gpio_isr_handler_add(pins->irq, jd9365tn_tp_isr, NULL) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 注册触摸中断失败");
        goto err_release_i2c;
    }
    if (xTaskCreate(jd9365tn_tp_task, "jd9365tn_tp", 4096, NULL, 5, &s_tp_task) != pdPASS) {
        ESP_LOGW(TAG, "⚠️ 触摸任务创建失败");
        gpio_isr_handler_remove(pins->irq);
        goto err_release_i2c;
    }

    // LVGL API 必须在 lvgl_port 锁内调用
    if (lvgl_port_lock(0)) {
        s_tp_indev = lv_indev_create();
        lv_indev_set_type(s_tp_indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_mode(s_tp_indev, LV_INDEV_MODE_EVENT);
        lv_indev_set_read_cb(s_tp_indev, jd9365tn_tp_read_cb);
        lv_indev_set_display(s_tp_indev, disp);
        lvgl_port_unlock();
    }
    ESP_LOGI(TAG, "✅ JD9365TN In-Cell 触摸已挂到 LVGL（0x%02X, INT=IO%d, %dkHz）",
             TP_ADDR, pins->irq, TP_I2C_HZ / 1000);
    return;

err_release_i2c:
    if (s_tp_dev) {
        i2c_master_bus_rm_device(s_tp_dev);
        s_tp_dev = NULL;
    }
    if (s_tp_bus) {
        i2c_del_master_bus(s_tp_bus);
        s_tp_bus = NULL;
    }
}

// ------------------------------------------------------------------
// 面板描述
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_jd9365tn_9_3in = {
    .video_id = "jd9365tn_9_3in",
    .name = "JD9365TN 9.3in",
    .h_res = JD9365TN_9_3IN_H_RES,
    .v_res = JD9365TN_9_3IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB565,
    // 开机为竖屏；横屏由 BOOT 键(GPIO35)切换，见 rotate_key.c。
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = jd9365tn_9_3in_lcd_init,
    .touch_attach = jd9365tn_touch_attach,
};
