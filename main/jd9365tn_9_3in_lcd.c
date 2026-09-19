// -*- coding: utf-8 -*-
// JD9365TN 9.3 寸 600x1600 MIPI-DSI 长条屏（天马 TM093XYKS01-00 模组，无触摸），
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
// ⚠️ 未经实机验证：方向、极性、刷新率均按厂家文档推导，首次点亮后按需调整。
//    若出现行相位错位/画面水平回卷，先试 dpi_config.flags.disable_lp = true
//    （GX610 与 JD9365TX 都靠这一项对齐厂家的连续 HS 视频模式）。

#include "jd9365tn_9_3in_lcd.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/mipi_dsi_hal.h"
#include "lvgl.h"

#include "lcd_panel.h"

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
// 升级 IDF 时必须重新核对 components/esp_lcd/dsi/mipi_dsi_priv.h 的布局。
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
    (void)touch_pins;   // 本屏无触摸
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
        // 0 = 让驱动按芯片版本选 PHY PLL 参考时钟：P4 v1.x 用 PLL_F20M，P4X(v3.x) 用 XTAL。
        // 旧宏 MIPI_DSI_PHY_CLK_SRC_DEFAULT 固定为 PLL_F20M，在 v3.x 上会在 esp_lcd_new_dsi_bus 里 abort()。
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
        .pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565,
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
        .flags.use_dma2d = true,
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
// 面板描述
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_jd9365tn_9_3in = {
    .name = "JD9365TN 9.3in",
    .h_res = JD9365TN_9_3IN_H_RES,
    .v_res = JD9365TN_9_3IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB565,
    // 600x1600 全屏 960k 像素，取 1/4 做绘制缓冲（RGB565 约 469KB x2，走 PSRAM）
    .buffer_px = JD9365TN_9_3IN_H_RES * JD9365TN_9_3IN_V_RES / 4,
    .double_buffer = true,
    .buff_dma = false,
    .buff_spiram = true,
    .sw_rotate = true,
    .direct_mode = false,
    .avoid_tearing = false,
    // 开机为竖屏；横屏由 BOOT 键(GPIO35)切换，见 rotate_key.c。
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = jd9365tn_9_3in_lcd_init,
    .touch_attach = NULL,
};
