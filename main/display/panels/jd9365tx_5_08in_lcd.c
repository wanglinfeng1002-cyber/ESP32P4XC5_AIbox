// -*- coding: utf-8 -*-
// JD9365TX 5.08 寸 720x720 MIPI-DSI（IVO G050PH 模组，Jadard In-Cell 触摸），
// 同时适配 11.6 寸 GXTI116-I4024E30A-01，两款共用初始化流程及触摸协议。
//
// 初始化序列取自厂家 2 Lane 版《9084----code 2lane.txt》（54 条，脚本转换）；
// 与 4 Lane 版仅 Page 0 / 0xCC 一项不同：0x31=2 Lane，0x33=4 Lane。
// 原文为 SSD2828 写法（SSD_SEND(0x11,...) = Generic Long Write），桥接芯片与
// 外围电源控制已剔除，复位由本文件 GPIO 时序实现。
//
// ⚠️ 与 JD9365DA(5 寸) 命令集不同（TX 用 0xDF 解锁/0xDE 翻页），不能套用
//    esp_lcd_jd9365 组件；本文件直接建 DPI 面板并经 DBI 口下发序列。
//
// 时序（厂家 .dsw）：HSA/HBP/HFP=20/40/20，VSA/VBP/VFP=2/19/120，pclk 42MHz；
// P4 DPI 时钟按 240MHz 整数分频取 40MHz，刷新率约 58.1Hz。
// SSD_MODE(0,1) 要求非突发 + 同步脉冲视频模式。

#include "jd9365tx_5_08in_lcd.h"

#include <string.h>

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

static const char *TAG = "jd9365tx";

// ============ MIPI DSI / DPI 参数 ============
#define LCD_MIPI_DSI_LANE_NUM           2      // P4 硬件上限
#define JD9365TX_11_6IN_H_RES           408
#define JD9365TX_11_6IN_V_RES           1920
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

// 🖐️ TP 复位轮数：2 = 显示序列下发后再复位一次 TP 并重下序列
//    （厂家要求 LCD 先点亮再复位 TP；本板 TP_RESET 与 LCD_RST 共用 IO26）。
#ifndef JD9365TX_TP_RESET_PASSES
#define JD9365TX_TP_RESET_PASSES  2
#endif

#ifndef JD9365TX_TEST_PATTERN
#define JD9365TX_TEST_PATTERN  0
#endif

// 🧪 TEST_PATTERN=1 输出 DSI host 彩条（绕过帧缓冲，仅验证链路/时序）；
//    DSI_READBACK 依赖面板 BTA 支持，默认关闭。
#ifndef JD9365TX_ENABLE_DSI_READBACK
#define JD9365TX_ENABLE_DSI_READBACK  0
#endif

static esp_ldo_channel_handle_t s_phy_ldo = NULL;

// ESP-IDF 5.5.x/6.1 没有公开 Generic Long Write 的 esp_lcd API，只在 HAL 层提供发送函数；
// 同时 esp_lcd_dsi_bus_handle_t 是不透明句柄。这里按私有对象前缀取出 HAL，
// 升级 IDF 时必须重新核对 components/esp_lcd/dsi/mipi_dsi_priv.h 的布局（v5.5.4 与 v6.1 已核对：
// 6.1 仅在 hal 之后追加 PHY 时钟字段，前缀未变）。
typedef struct {
    int bus_id;
    mipi_dsi_hal_context_t hal;
} jd9365tx_idf_5_5_dsi_bus_prefix_t;

#define JD9365TX_MAX_GENERIC_PAYLOAD  64

static mipi_dsi_hal_context_t *jd9365tx_get_dsi_hal(esp_lcd_dsi_bus_handle_t dsi_bus)
{
    return &((jd9365tx_idf_5_5_dsi_bus_prefix_t *)dsi_bus)->hal;
}

static esp_err_t jd9365tx_generic_long_write(esp_lcd_dsi_bus_handle_t dsi_bus,
                                              uint8_t cmd, const uint8_t *data,
                                              size_t data_bytes)
{
    uint8_t payload[JD9365TX_MAX_GENERIC_PAYLOAD] = {cmd};
    ESP_RETURN_ON_FALSE(data_bytes + 1 <= sizeof(payload), ESP_ERR_INVALID_SIZE, TAG,
                        "Generic Long Write 载荷过长：%u 字节", (unsigned)(data_bytes + 1));
    if (data_bytes) {
        memcpy(payload + 1, data, data_bytes);
    }
    mipi_dsi_hal_host_gen_write_long_packet(jd9365tx_get_dsi_hal(dsi_bus), 0,
                                            MIPI_DSI_DT_GENERIC_LONG_WRITE,
                                            payload, data_bytes + 1);
    return ESP_OK;
}

static void jd9365tx_generic_short_write_command(esp_lcd_dsi_bus_handle_t dsi_bus,
                                                  uint8_t cmd)
{
    mipi_dsi_hal_host_gen_write_short_packet(jd9365tx_get_dsi_hal(dsi_bus), 0,
                                             MIPI_DSI_DT_GENERIC_SHORT_WRITE_1, cmd);
}

// 一条初始化命令：命令字 + 参数 + 参数字节数 + 之后的延时(ms)
typedef struct {
    uint8_t cmd;
    const uint8_t *data;
    size_t data_bytes;
    unsigned int delay_ms;
} jd9365tx_init_cmd_t;

// ------------------------------------------------------------------
// 厂家初始化序列（54 条，逐条转换自厂家代码，勿凭直觉改）
// ------------------------------------------------------------------
static const jd9365tx_init_cmd_t lcd_init_cmds[] = {
    {0xDF, (uint8_t[]){0x90, 0x84, 0x14}, 3, 1},
    {0xDE, (uint8_t[]){0x00}, 1, 0},
    {0xBB, (uint8_t[]){0x44, 0x67, 0xB5, 0x22, 0x22, 0xAA}, 6, 1},
    {0xDE, (uint8_t[]){0x02}, 1, 0},
    {0xB7, (uint8_t[]){0x16, 0x00, 0x6E, 0x00, 0x33}, 5, 1},
    {0xDE, (uint8_t[]){0x00}, 1, 0},
    {0xB3, (uint8_t[]){0x00, 0x01, 0x53, 0x53, 0x2B, 0x2B, 0x50, 0x00, 0x70, 0xB6}, 10, 1},
    {0xBC, (uint8_t[]){0x0C, 0x38, 0x88}, 3, 1},
    {0xBD, (uint8_t[]){0x00, 0x41, 0x41}, 3, 1},
    {0xBF, (uint8_t[]){0x10, 0x35, 0xC3}, 3, 1},
    {0xC0, (uint8_t[]){0xBD, 0xBD}, 2, 1},
    {0xC3, (uint8_t[]){0x03, 0x09, 0x00, 0x05, 0x30, 0xFD}, 6, 1},
    {0xC4, (uint8_t[]){0x06, 0xFE, 0x0E, 0xEA, 0x06, 0x31, 0x07, 0x75, 0x07, 0x75, 0x07, 0x75, 0x00, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xE0}, 24, 1},
    {0xC5, (uint8_t[]){0x01, 0x00, 0x8C, 0x00, 0x5E, 0x01, 0x7D, 0x09, 0x60, 0x02, 0xD0, 0x02, 0xD0, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x01, 0x0E, 0x01, 0x92, 0x02, 0x00, 0x02, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 36, 1},
    {0xC6, (uint8_t[]){0x01, 0x47, 0x00, 0x78, 0x00, 0x14, 0x28, 0x82, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01}, 16, 1},
    {0xC8, (uint8_t[]){0x10, 0x68, 0xB4}, 3, 1},
    {0xCB, (uint8_t[]){0x7C, 0x60, 0x50, 0x3A, 0x2A, 0x21, 0x13, 0x19, 0x06, 0x24, 0x28, 0x2B, 0x4C, 0x3C, 0x46, 0x3A, 0x39, 0x2E, 0x20, 0x14, 0x06, 0x7C, 0x60, 0x50, 0x3A, 0x2A, 0x21, 0x13, 0x19, 0x06, 0x24, 0x28, 0x2B, 0x4C, 0x3C, 0x46, 0x3A, 0x39, 0x2E, 0x20, 0x14, 0x06}, 42, 1},
    {0xCC, (uint8_t[]){0x31}, 1, 1}, // 厂家 2 Lane 版；4 Lane 版为 0x33
    {0xCD, (uint8_t[]){0x34, 0x06, 0x34, 0x06, 0x34, 0x06, 0x34, 0x06, 0x1A, 0x1A, 0x1A, 0x1A}, 12, 1},
    {0xCE, (uint8_t[]){0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 56, 1},
    {0xCF, (uint8_t[]){0x40, 0x00, 0x00, 0x3F, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xFF, 0xFF, 0x00, 0x00, 0x00}, 18, 1},
    {0xD0, (uint8_t[]){0x00, 0x3F, 0x07, 0x3F, 0x24, 0x1B, 0x19, 0x17, 0x15, 0x13, 0x11, 0x01, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36}, 23, 1},
    {0xD1, (uint8_t[]){0x00, 0x3F, 0x3F, 0x06, 0x3F, 0x24, 0x1A, 0x18, 0x16, 0x14, 0x12, 0x10, 0x00, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36}, 23, 1},
    {0xD2, (uint8_t[]){0x00, 0x3F, 0x00, 0x24, 0x3F, 0x10, 0x12, 0x14, 0x16, 0x18, 0x1A, 0x06, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36}, 23, 1},
    {0xD3, (uint8_t[]){0x00, 0xBF, 0xBF, 0x81, 0xA4, 0xBF, 0x11, 0x13, 0x15, 0x17, 0x19, 0x1B, 0x07, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36}, 23, 1},
    {0xD4, (uint8_t[]){0x00, 0x20, 0x0D, 0x01, 0x03, 0x20, 0x04, 0x00, 0x00, 0x00, 0x05, 0x81, 0x02, 0xE7, 0x01, 0x23, 0x45, 0x60, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x05, 0x20, 0x02, 0xE9, 0x01, 0x03, 0x80, 0x0D, 0x00, 0x02, 0x02, 0xD8, 0x02, 0xD8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x40, 0x01, 0x00, 0x00, 0x20, 0x00}, 56, 1},
    {0xD5, (uint8_t[]){0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x0A, 0x78, 0x00, 0x00, 0x03, 0x5D, 0xB4, 0xA0, 0x11, 0x00, 0x00, 0x00, 0x00, 0x2F, 0x04}, 28, 1},
    {0xD7, (uint8_t[]){0x00, 0x01, 0xFF, 0x01, 0xFF, 0x01, 0xFF, 0x01, 0xFF, 0x01, 0xFF, 0x01, 0xFF, 0x01, 0xFF}, 15, 1},
    {0xDE, (uint8_t[]){0x01}, 1, 0},
    {0xB7, (uint8_t[]){0x43, 0x00, 0x00, 0x00, 0x08}, 5, 1},
    {0xC7, (uint8_t[]){0x14, 0x14, 0x04, 0x04}, 4, 1},
    {0xCD, (uint8_t[]){0x30, 0x53}, 2, 1},
    {0xCE, (uint8_t[]){0x09, 0x00, 0xE0, 0x00, 0xE0}, 5, 1},
    {0xCF, (uint8_t[]){0x00, 0x65}, 2, 1},
    {0xDE, (uint8_t[]){0x02}, 1, 0},
    {0xB3, (uint8_t[]){0x4A, 0xA3, 0xE2, 0x2F, 0x43}, 5, 1},
    {0xB4, (uint8_t[]){0x7F}, 1, 1},
    {0xBB, (uint8_t[]){0x00, 0x7D, 0x00, 0x00, 0x00, 0x00, 0x00, 0x41, 0x40, 0x43, 0x04}, 11, 1},
    {0xBD, (uint8_t[]){0x1B}, 1, 1},
    {0xBF, (uint8_t[]){0x0F, 0x03}, 2, 1},
    {0xC1, (uint8_t[]){0x50, 0x40, 0x00, 0x00, 0x00, 0x02, 0x02, 0x02, 0x02, 0x00, 0x00, 0x00, 0x00}, 13, 1},
    {0xC3, (uint8_t[]){0x20, 0xFF}, 2, 1},
    {0xC4, (uint8_t[]){0x00, 0x11, 0x07, 0x00, 0x18, 0x01, 0x08}, 7, 1},
    {0xC6, (uint8_t[]){0x48, 0x00}, 2, 1},
    {0xE5, (uint8_t[]){0x00, 0x3C, 0x3C, 0x27, 0x8D, 0x09, 0x00, 0xC2, 0x01, 0x30, 0x05, 0x00, 0x00, 0x05, 0x00}, 15, 1},
    {0xE6, (uint8_t[]){0x10, 0x0B, 0x4E, 0x00, 0x00}, 5, 1},
    {0xE9, (uint8_t[]){0x10, 0xA0, 0xA0}, 3, 1},
    {0xEC, (uint8_t[]){0x0C, 0x77, 0x0D}, 3, 1},
    {0xDE, (uint8_t[]){0x03}, 1, 0},
    {0xD1, (uint8_t[]){0x00, 0x00, 0x39, 0xFF, 0x08}, 5, 1},
    {0xDE, (uint8_t[]){0x00}, 1, 0},
    {0x35, (uint8_t[]){0x00}, 1, 50},
    {0x11, (uint8_t[]){0x00}, 0, 150},
    {0x29, (uint8_t[]){0x00}, 0, 50},
};

// 厂家 20261109 2 Lane 表，Page 0 / CC=0x31。
static const jd9365tx_init_cmd_t lcd_init_cmds_11_6in[] = {
    {0xDF, (const uint8_t[]){0x90, 0x84, 0x14}, 3, 0},
    {0xDE, (const uint8_t[]){0x00}, 1, 0},
    {0xBB, (const uint8_t[]){0x45, 0x5D, 0xB5, 0x22, 0x22, 0xAA}, 6, 0},
    {0xDE, (const uint8_t[]){0x02}, 1, 0},
    {0xB7, (const uint8_t[]){0x0F, 0x00, 0x6E, 0xCC, 0xFF}, 5, 0},
    {0xDE, (const uint8_t[]){0x00}, 1, 0},
    {0xB2, (const uint8_t[]){0x01, 0x23, 0x62, 0x88, 0x98, 0x23, 0x2D, 0x07}, 8, 0},
    {0xB3, (const uint8_t[]){0x00, 0x01, 0x50, 0x50, 0x3C, 0x3C, 0xA0, 0x00, 0x20, 0xB6}, 10, 0},
    {0xBC, (const uint8_t[]){0x0C, 0x28, 0x88}, 3, 0},
    {0xBD, (const uint8_t[]){0x00, 0x2A, 0x96}, 3, 0},
    {0xBF, (const uint8_t[]){0x10, 0x35, 0xC3}, 3, 0},
    {0xC0, (const uint8_t[]){0xBD, 0xBD}, 2, 0},
    {0xC3, (const uint8_t[]){0x03, 0x09, 0x00, 0x03, 0x1E, 0x9F}, 6, 0},
    {0xC4, (const uint8_t[]){0x04, 0xA0, 0x09, 0x93, 0x04, 0x1F, 0x05, 0x39, 0x05, 0x39, 0x05, 0x39,
                       0x00, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xE0}, 24, 0},
    {0xC5, (const uint8_t[]){0x01, 0x00, 0x8C, 0x00, 0x5E, 0x01, 0x7D, 0x09, 0x60, 0x01, 0x98, 0x07,
                       0x80, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x01, 0x0E,
                       0x01, 0x92, 0x02, 0x00, 0x02, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 36, 0},
    {0xC6, (const uint8_t[]){0x00, 0xA0, 0x00, 0xC8, 0x00, 0x1D, 0x14, 0x82, 0x00, 0x00, 0x00, 0x01,
                       0x00, 0x01, 0x00, 0x01}, 16, 0},
    {0xC8, (const uint8_t[]){0x30, 0xC0, 0x66}, 3, 0},
    {0xCB, (const uint8_t[]){0x7A, 0x70, 0x67, 0x59, 0x4E, 0x4B, 0x3C, 0x40, 0x2B, 0x44, 0x42, 0x42,
                       0x5F, 0x4C, 0x52, 0x43, 0x3F, 0x32, 0x21, 0x15, 0x0E, 0x7A, 0x70, 0x67,
                       0x59, 0x4E, 0x4B, 0x3C, 0x40, 0x2B, 0x44, 0x42, 0x42, 0x5F, 0x4C, 0x52,
                       0x43, 0x3F, 0x32, 0x21, 0x15, 0x0E}, 42, 0},
    {0xCC, (const uint8_t[]){0x31}, 1, 0},
    {0xCD, (const uint8_t[]){0x18, 0x0A, 0x18, 0x0A, 0x18, 0x0A, 0x18, 0x0A, 0x18, 0x18, 0x17, 0x17}, 12, 0},
    {0xCE, (const uint8_t[]){0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF,
                       0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 56, 0},
    {0xCF, (const uint8_t[]){0x40, 0x00, 0x00, 0x3F, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                       0x3F, 0xFF, 0xFF, 0x00, 0x00, 0x00}, 18, 0},
    {0xD0, (const uint8_t[]){0x00, 0x3F, 0x09, 0x07, 0x3F, 0x3F, 0x2A, 0x2B, 0x1F, 0x1D, 0x1B, 0x19,
                       0x17, 0x15, 0x13, 0x11, 0x03, 0x01, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F}, 23, 0},
    {0xD1, (const uint8_t[]){0x00, 0x3F, 0x08, 0x06, 0x3F, 0x3F, 0x2A, 0x2B, 0x1E, 0x1C, 0x1A, 0x18,
                       0x16, 0x14, 0x12, 0x10, 0x02, 0x00, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F}, 23, 0},
    {0xD2, (const uint8_t[]){0x00, 0x3F, 0x00, 0x02, 0x3F, 0x3F, 0x2A, 0x2B, 0x10, 0x12, 0x14, 0x16,
                       0x18, 0x1A, 0x1C, 0x1E, 0x06, 0x08, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F}, 23, 0},
    {0xD3, (const uint8_t[]){0x00, 0xBF, 0x81, 0x83, 0xBF, 0xBF, 0x2A, 0x2B, 0x11, 0x13, 0x15, 0x17,
                       0x19, 0x1B, 0x1D, 0x1F, 0x07, 0x09, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F}, 23, 0},
    {0xD4, (const uint8_t[]){0x00, 0x60, 0x09, 0x03, 0x02, 0x40, 0x01, 0x00, 0x00, 0x00, 0x07, 0x83,
                       0x07, 0xA1, 0x03, 0x44, 0x45, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
                       0x07, 0x20, 0x07, 0xA4, 0x01, 0x03, 0x00, 0x0A, 0x00, 0x0A, 0x07, 0xA6,
                       0x07, 0xA6, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                       0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x20, 0x00}, 56, 0},
    {0xD5, (const uint8_t[]){0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3E, 0x00, 0x00,
                       0x00, 0x0A, 0x3B, 0x00, 0x00, 0x08, 0x66, 0xF7, 0xA0, 0x07, 0x00, 0x00,
                       0x20, 0x00, 0x2F, 0x04}, 28, 0},
    {0xD7, (const uint8_t[]){0x00, 0x01, 0x6E, 0x01, 0x6E, 0x01, 0x6E, 0x01, 0x6E, 0x01, 0x6E, 0x01,
                       0x6E, 0x01, 0x6E}, 15, 0},
    {0xDE, (const uint8_t[]){0x01}, 1, 0},
    {0xB7, (const uint8_t[]){0x50, 0x09}, 2, 0},
    {0xC7, (const uint8_t[]){0x14, 0x14, 0x04, 0x04, 0x47}, 5, 0},
    {0xCD, (const uint8_t[]){0x30, 0x53}, 2, 0},
    {0xCE, (const uint8_t[]){0x09, 0x00, 0xE0, 0x00, 0xE0}, 5, 0},
    {0xDE, (const uint8_t[]){0x02}, 1, 0},
    {0xB3, (const uint8_t[]){0x4A, 0xE3, 0xE2, 0x2F, 0x43}, 5, 0},
    {0xB4, (const uint8_t[]){0x7F}, 1, 0},
    {0xBB, (const uint8_t[]){0x00, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x41, 0x40, 0x43, 0x00}, 11, 0},
    {0xBD, (const uint8_t[]){0x1B}, 1, 0},
    {0xBF, (const uint8_t[]){0x0F, 0x03}, 2, 0},
    {0xC1, (const uint8_t[]){0x48, 0x40, 0x00, 0x00, 0x00, 0x02, 0x02, 0x02, 0x02, 0x00, 0x00, 0x00,
                       0x00}, 13, 0},
    {0xC2, (const uint8_t[]){0x02, 0x42, 0x50, 0x00, 0x02, 0xE0, 0x31, 0x73, 0xFE}, 9, 0},
    {0xC3, (const uint8_t[]){0x20, 0xFF}, 2, 0},
    {0xC4, (const uint8_t[]){0x00, 0x11, 0x07, 0x00, 0x0E, 0x01, 0x08}, 7, 0},
    {0xC6, (const uint8_t[]){0x4A, 0x00}, 2, 0},
    {0xE5, (const uint8_t[]){0x00, 0xA0, 0xA0, 0x19, 0xC8, 0x09, 0x00, 0xC2, 0x01, 0x30, 0x05, 0x00,
                       0x00, 0x05, 0x00}, 15, 0},
    {0xE6, (const uint8_t[]){0x10, 0x29, 0xC6, 0x00, 0x00}, 5, 0},
    {0xE9, (const uint8_t[]){0x10, 0xA0, 0xA0}, 3, 0},
    {0xEC, (const uint8_t[]){0x1C, 0x77, 0x0D}, 3, 0},
    {0xDE, (const uint8_t[]){0x03}, 1, 0},
    {0xD1, (const uint8_t[]){0x00, 0x00, 0x39, 0xFF, 0x08}, 5, 0},
    {0xED, (const uint8_t[]){0x00}, 1, 0},
    {0xEE, (const uint8_t[]){0x00, 0x04, 0xC8}, 3, 0},
    {0xDE, (const uint8_t[]){0x00}, 1, 0},
    {0x35, NULL, 0, 30},
    {0x11, NULL, 0, 120},
    {0x29, NULL, 0, 50},
};

typedef struct {
    const char *name;
    unsigned lane_rate_mbps;
    unsigned dpi_clock_mhz;
    lcd_color_format_t color_format;
    esp_lcd_video_timing_t timing;
    unsigned reset_high_ms;
    unsigned reset_low_ms;
    unsigned reset_release_ms;
    unsigned reset_passes;
    const jd9365tx_init_cmd_t *commands;
    size_t command_count;
} jd9365tx_panel_config_t;

static const jd9365tx_panel_config_t panel_5_08in = {
    .name = "5.08 寸",
    // 非突发模式按像素流配置速率，40 MHz × 16 bit / 2 Lane = 320 Mbps。
    .lane_rate_mbps = 320,
    .dpi_clock_mhz = 40,
    .color_format = LCD_COLOR_FMT_RGB565,
    .timing = {
        .h_size = JD9365TX_5_08IN_H_RES,
        .v_size = JD9365TX_5_08IN_V_RES,
        .hsync_pulse_width = 20,
        .hsync_back_porch = 40,
        .hsync_front_porch = 20,
        .vsync_pulse_width = 2,
        .vsync_back_porch = 19,
        .vsync_front_porch = 120,
    },
    .reset_high_ms = 10,
    .reset_low_ms = 100,
    .reset_release_ms = 200,
    .reset_passes = JD9365TX_TP_RESET_PASSES,
    .commands = lcd_init_cmds,
    .command_count = sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]),
};

static const jd9365tx_panel_config_t panel_11_6in = {
    .name = "11.6 寸 GXTI116-I4024E30A-01",
    // 厂家 60.456 MHz 按 ESP32-P4 的 240 MHz 时钟取 60 MHz。
    .lane_rate_mbps = 720,
    .dpi_clock_mhz = 60,
    .color_format = LCD_COLOR_FMT_RGB888,
    .timing = {
        .h_size = JD9365TX_11_6IN_H_RES,
        .v_size = JD9365TX_11_6IN_V_RES,
        .hsync_pulse_width = 20,
        .hsync_back_porch = 20,
        .hsync_front_porch = 10,
        .vsync_pulse_width = 2,
        .vsync_back_porch = 28,
        .vsync_front_porch = 250,
    },
    .reset_high_ms = 5,
    .reset_low_ms = 10,
    // 压缩厂家序列的首部连续等待，保留总延时。
    .reset_release_ms = 120 + 71,
    .reset_passes = 1,
    .commands = lcd_init_cmds_11_6in,
    .command_count = sizeof(lcd_init_cmds_11_6in) / sizeof(lcd_init_cmds_11_6in[0]),
};

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t jd9365tx_lcd_init(const jd9365tx_panel_config_t *config,
                                   gpio_num_t pin_rst, gpio_num_t pin_bl,
                                   esp_lcd_panel_handle_t *out_panel,
                                   esp_lcd_panel_handle_t *out_ctrl,
                                   esp_lcd_panel_io_handle_t *out_io)
{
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
        .lane_bit_rate_mbps = config->lane_rate_mbps,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus), TAG, "新建 DSI 总线失败");

    // 3. DBI 命令接口（下发厂家序列用）
    esp_lcd_panel_io_handle_t io = NULL;
    const esp_lcd_dbi_io_config_t dbi_config = {
        .virtual_channel = 0,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG, "新建 DBI IO 失败");

    // RGB 格式贯穿 DPI 帧缓冲和 DSI 视频流。IDF 6.1 可直接选非突发同步脉冲。
    const esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = config->dpi_clock_mhz,
        .in_color_format = config->color_format,
        .out_color_format = config->color_format,
        .num_fbs = 2,
        .video_burst_type = MIPI_DSI_VIDEO_NON_BURST_WITH_SYNC_PULSES,
        .video_timing = config->timing,
        .flags.disable_lp = true,
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_dpi(dsi_bus, &dpi_config, &panel), TAG, "新建 DPI 面板失败");
    ESP_LOGI(TAG, "DSI 已配置为 %d Lane，每 Lane %u Mbps，非突发同步脉冲模式",
             LCD_MIPI_DSI_LANE_NUM, config->lane_rate_mbps);

    const gpio_config_t rst_cfg = {
        .pin_bit_mask = 1ULL << pin_rst,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&rst_cfg), TAG, "复位脚配置失败");
    gpio_set_level(pin_rst, 1);
    vTaskDelay(pdMS_TO_TICKS(config->reset_high_ms));
    gpio_set_level(pin_rst, 0);
    vTaskDelay(pdMS_TO_TICKS(config->reset_low_ms));
    gpio_set_level(pin_rst, 1);
    vTaskDelay(pdMS_TO_TICKS(config->reset_release_ms));

#if JD9365TX_ENABLE_DSI_READBACK
    // 5.5 读面板 ID：验证 DSI LP 链路双向可通（期望 93 65 xx）
    {
        uint8_t id[3] = {0};
        esp_err_t rd = esp_lcd_panel_io_rx_param(io, 0x04, id, sizeof(id));   // RDDID
        if (rd == ESP_OK) {
            ESP_LOGW(TAG, "🔍 面板 ID(0x04) = %02X %02X %02X", id[0], id[1], id[2]);
        } else {
            ESP_LOGW(TAG, "🔍 面板 ID 读取失败：%s（DSI LP 链路可能不通）",
                     esp_err_to_name(rd));
        }
    }
#endif

    // 6. 下发厂家 2 Lane 初始化序列（LP 模式，视频流尚未启动）
    for (unsigned pass = 0; pass < config->reset_passes; pass++) {
        if (pass == 1) {
            // 🖐️ 厂家要求「LCD 先点亮 → 再复位 TP」；本板复位脚共用 IO26，
            //    故首轮显示序列下发后补一次复位，再重下序列恢复画面。
            ESP_LOGW(TAG, "🖐️ 显示序列已下发，按厂家要求补一次 TP 复位后重下序列");
            gpio_set_level(pin_rst, 1);
            vTaskDelay(pdMS_TO_TICKS(5));
            gpio_set_level(pin_rst, 0);
            vTaskDelay(pdMS_TO_TICKS(20));
            gpio_set_level(pin_rst, 1);
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        for (size_t i = 0; i < config->command_count; i++) {
            if (config->commands[i].data_bytes) {
                ESP_RETURN_ON_ERROR(jd9365tx_generic_long_write(dsi_bus, config->commands[i].cmd,
                                                                config->commands[i].data,
                                                                config->commands[i].data_bytes),
                                    TAG, "Generic Long Write 命令 0x%02X 失败", config->commands[i].cmd);
            } else {
                jd9365tx_generic_short_write_command(dsi_bus, config->commands[i].cmd);
            }
            if (config->commands[i].delay_ms) {
                vTaskDelay(pdMS_TO_TICKS(config->commands[i].delay_ms));
            }
        }
    }
    ESP_LOGI(TAG, "📡 厂家 2 Lane 面板参数已生效（Page 0 / CC=0x31）");
    ESP_LOGI(TAG, "📜 厂家 Generic Write 初始化序列下发完成（%u 条）",
             (unsigned)config->command_count);

#if JD9365TX_ENABLE_DSI_READBACK
    // 初始化后再读一次电源/显示状态，确认序列是否真的被执行
    {
        uint8_t pm = 0, dm = 0;
        if (esp_lcd_panel_io_rx_param(io, 0x0A, &pm, 1) == ESP_OK) {   // RDDPM
            ESP_LOGW(TAG, "🔍 电源模式(0x0A) = 0x%02X（bit4=睡眠退出 bit2=显示开）", pm);
        }
        if (esp_lcd_panel_io_rx_param(io, 0x0D, &dm, 1) == ESP_OK) {   // RDDIM
            ESP_LOGW(TAG, "🔍 显示模式(0x0D) = 0x%02X", dm);
        }
    }
#endif

    // 7. 启动 DPI 视频流
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");

#if JD9365TX_TEST_PATTERN
    ESP_ERROR_CHECK(esp_lcd_dpi_panel_set_pattern(panel, MIPI_DSI_PATTERN_BAR_VERTICAL));
    ESP_LOGW(TAG, "🧪 已启用 DPI 垂直彩条测试图案（JD9365TX_TEST_PATTERN=1）");
#else
    ESP_LOGI(TAG, "🖥️ DPI 硬件彩条已关闭，使用 LVGL 帧缓冲输出");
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
    ESP_LOGI(TAG, "JD9365TX %s 初始化完成（%ux%u，%s）",
             config->name, (unsigned)config->timing.h_size, (unsigned)config->timing.v_size,
             config->color_format == LCD_COLOR_FMT_RGB888 ? "RGB888" : "RGB565");
    return ESP_OK;
}


static esp_err_t jd9365tx_5_08in_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                          const lcd_touch_pins_t *touch_pins,
                                          esp_lcd_panel_handle_t *out_panel,
                                          esp_lcd_panel_handle_t *out_ctrl,
                                          esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;
    return jd9365tx_lcd_init(&panel_5_08in, pin_rst, pin_bl, out_panel, out_ctrl, out_io);
}


static esp_err_t jd9365tx_11_6in_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                          const lcd_touch_pins_t *touch_pins,
                                          esp_lcd_panel_handle_t *out_panel,
                                          esp_lcd_panel_handle_t *out_ctrl,
                                          esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;
    return jd9365tx_lcd_init(&panel_11_6in, pin_rst, pin_bl, out_panel, out_ctrl, out_io);
}

// ------------------------------------------------------------------
// In-Cell 触摸（JD9365TX 内置，I2C 0x68）——协议依据 Jadard 官方文档
// ------------------------------------------------------------------
//   引脚：INT=IO27（低有效，Type II） SDA/SCL=IO28/29 RST 与 LCD 共用 IO26
//   寄存器：CHIP_ID 0x40008076（期望 0x9084） 软复位 0x40008004=0xA5
//           Por Init 0x40008081=0x00  固件版本 0x20000F1C
//           分辨率 0x20000904（小端）  报点 0x20011120（X/Y 大端）
//   Backdoor 进入指令：F2 AA 55 0F F0 68
//
// ⚠️ 铁律：绝不在 LVGL 周期回调里盲读触摸 I2C（空闲乱帧会成幻影触摸）。
//    用 LV_INDEV_MODE_EVENT：ISR 通知 → 任务读 I2C → 推送 LVGL。
#define TP_I2C_PORT               I2C_NUM_0
// 厂家调试指导明确"i2c 速率建议 100K 或 200K"，400K 超出建议范围。
#define TP_I2C_HZ                 200000
#define TP_ADDR                   0x68
#define TP_CHIP_ID                0x9084
#define TP_CHIP_ID_REG            0x40008076
#define TP_SOFT_RESET_REG         0x40008004
#define TP_POR_INIT_REG           0x40008081
#define TP_FW_VERSION_REG         0x20000F1C
#define TP_RESOLUTION_REG         0x20000904
#define TP_REPORT_REG             0x20011120
#define TP_REPORT_BYTES           60
#define TP_REPORT_HEADER_BYTES    7
#define TP_MAX_POINTS             5
#define TP_I2C_TIMEOUT_MS         200
#define TP_BACKDOOR_READ_OPTION   0x03

#ifndef JD9365TX_TOUCH_DUMP
#define JD9365TX_TOUCH_DUMP  1
#endif

typedef struct {
    uint16_t x;
    uint16_t y;
} tp_point_t;

typedef enum {
    TP_ACCESS_DIRECT,
    TP_ACCESS_BACKDOOR,
} tp_access_mode_t;

static i2c_master_bus_handle_t s_tp_bus;
static i2c_master_dev_handle_t s_tp_dev;
static TaskHandle_t            s_tp_task;
static lv_indev_t             *s_tp_indev;
static portMUX_TYPE            s_tp_lock = portMUX_INITIALIZER_UNLOCKED;
static tp_point_t              s_tp_cache;
static bool                    s_tp_pressed;
static gpio_num_t              s_tp_int_pin = GPIO_NUM_NC;
static uint16_t                s_tp_native_x = JD9365TX_5_08IN_H_RES;
static uint16_t                s_tp_native_y = JD9365TX_5_08IN_V_RES;
static uint16_t                s_tp_display_x = JD9365TX_5_08IN_H_RES;
static uint16_t                s_tp_display_y = JD9365TX_5_08IN_V_RES;
static uint32_t                s_tp_frame_log_count;
static uint32_t                s_tp_read_error_count;
static tp_access_mode_t        s_tp_access_mode = TP_ACCESS_BACKDOOR;
static uint8_t                 s_tp_backdoor_read_option = TP_BACKDOOR_READ_OPTION;

static esp_err_t jd9365tx_touch_enter_backdoor(void)
{
    ESP_RETURN_ON_FALSE(s_tp_dev, ESP_ERR_INVALID_STATE, TAG, "触摸 I2C 尚未初始化");

    // 每次寄存器操作前重发，兼容软复位后 Backdoor 状态丢失
    static const uint8_t command[] = {0xF2, 0xAA, 0x55, 0x0F, 0xF0, 0x68};
    const esp_err_t ret = i2c_master_transmit(s_tp_dev, command, sizeof(command),
                                               TP_I2C_TIMEOUT_MS);
    if (ret == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(1));   // 留 1ms 完成模式切换
    }
    return ret;
}

// SRAM(0x2xxxxxxx) 读法（厂家 RTOS 参考代码）：裸 4 字节地址 → STOP → 50us →
// 新 START 连续读，不进后门。Backdoor F3 只对 0x4 硬件寄存器有效。
static esp_err_t jd9365tx_touch_sram_read(uint32_t reg, void *data, size_t data_bytes)
{
    ESP_RETURN_ON_FALSE(s_tp_dev && data && data_bytes, ESP_ERR_INVALID_ARG, TAG,
                        "触摸 SRAM 读取参数无效");
    const uint8_t addr[4] = {
        (uint8_t)(reg >> 24), (uint8_t)(reg >> 16),
        (uint8_t)(reg >> 8), (uint8_t)reg,
    };
    ESP_RETURN_ON_ERROR(i2c_master_transmit(s_tp_dev, addr, sizeof(addr),
                                            TP_I2C_TIMEOUT_MS),
                        TAG, "发送 SRAM 地址 0x%08lX 失败", (unsigned long)reg);
    esp_rom_delay_us(50);
    return i2c_master_receive(s_tp_dev, data, data_bytes, TP_I2C_TIMEOUT_MS);
}

static esp_err_t jd9365tx_touch_reg_read(uint32_t reg, void *data, size_t data_bytes)
{
    ESP_RETURN_ON_FALSE(s_tp_dev && data && data_bytes, ESP_ERR_INVALID_ARG, TAG,
                        "触摸寄存器读取参数无效");

    // SRAM 空间走厂家 RTOS 读法；0x4 硬件寄存器空间维持已验证的 Backdoor 路径
    if ((reg >> 28) == 0x2) {
        return jd9365tx_touch_sram_read(reg, data, data_bytes);
    }

    uint8_t request[6];
    if (s_tp_access_mode == TP_ACCESS_BACKDOOR) {
        ESP_RETURN_ON_ERROR(jd9365tx_touch_enter_backdoor(), TAG,
                            "进入触摸 Backdoor 模式失败");
        request[0] = 0xF3;
        request[1] = (uint8_t)(reg >> 24);
        request[2] = (uint8_t)(reg >> 16);
        request[3] = (uint8_t)(reg >> 8);
        request[4] = (uint8_t)reg;
        // 尾字节按地址空间：0x4 空间用 0x03，0x2 空间用 0x01（厂家抓包）
        request[5] = ((reg >> 28) == 0x2) ? 0x01 : s_tp_backdoor_read_option;
    } else {
        ESP_RETURN_ON_FALSE(data_bytes <= UINT16_MAX, ESP_ERR_INVALID_SIZE, TAG,
                            "触摸寄存器 0x%08lX 读取长度过大：%u",
                            (unsigned long)reg, (unsigned)data_bytes);
        request[0] = (uint8_t)(reg >> 24);
        request[1] = (uint8_t)(reg >> 16);
        request[2] = (uint8_t)(reg >> 8);
        request[3] = (uint8_t)reg;
        request[4] = (uint8_t)(data_bytes >> 8);
        request[5] = (uint8_t)data_bytes;
    }

    // ⚠️ 写地址与读数据必须用重复起始(Sr)连成一笔事务（厂家抓包如此）；
    //    拆成 STOP + 新 START 会读回全 0。
    return i2c_master_transmit_receive(s_tp_dev, request, sizeof(request),
                                       data, data_bytes, TP_I2C_TIMEOUT_MS);
}

static esp_err_t jd9365tx_touch_reg_write_u8(uint32_t reg, uint8_t value)
{
    ESP_RETURN_ON_FALSE(s_tp_dev, ESP_ERR_INVALID_STATE, TAG, "触摸 I2C 尚未初始化");
    uint8_t packet[6];
    size_t packet_bytes;
    if (s_tp_access_mode == TP_ACCESS_BACKDOOR) {
        ESP_RETURN_ON_ERROR(jd9365tx_touch_enter_backdoor(), TAG,
                            "进入触摸 Backdoor 模式失败");
        packet[0] = 0xF2;
        packet[1] = (uint8_t)(reg >> 24);
        packet[2] = (uint8_t)(reg >> 16);
        packet[3] = (uint8_t)(reg >> 8);
        packet[4] = (uint8_t)reg;
        packet[5] = value;
        packet_bytes = 6;
    } else {
        packet[0] = (uint8_t)(reg >> 24);
        packet[1] = (uint8_t)(reg >> 16);
        packet[2] = (uint8_t)(reg >> 8);
        packet[3] = (uint8_t)reg;
        packet[4] = value;
        packet_bytes = 5;
    }
    return i2c_master_transmit(s_tp_dev, packet, packet_bytes, TP_I2C_TIMEOUT_MS);
}

static uint16_t jd9365tx_touch_decode_chip_id(const uint8_t data[2])
{
    return ((uint16_t)data[1] << 8) | data[0];
}

static const char *jd9365tx_touch_access_name(void)
{
    return s_tp_access_mode == TP_ACCESS_DIRECT ? "直接模式" :
           (s_tp_backdoor_read_option == 0x01 ? "Backdoor-01" : "Backdoor-03");
}

static esp_err_t jd9365tx_touch_detect_protocol(uint16_t *chip_id, uint8_t raw[2])
{
    static const struct {
        tp_access_mode_t mode;
        uint8_t option;
    } candidates[] = {
        {TP_ACCESS_DIRECT, 0x00},
        {TP_ACCESS_BACKDOOR, 0x03},
        {TP_ACCESS_BACKDOOR, 0x01},
    };

    esp_err_t last_error = ESP_OK;
    for (int recovery = 0; recovery < 2; ++recovery) {
        for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
            s_tp_access_mode = candidates[i].mode;
            s_tp_backdoor_read_option = candidates[i].option;

            if (recovery) {
                // 首轮无效则按厂家要求执行软复位 + Por Init 后重试
                last_error = jd9365tx_touch_reg_write_u8(TP_SOFT_RESET_REG, 0xA5);
                if (last_error == ESP_OK) {
                    vTaskDelay(pdMS_TO_TICKS(10));
                    last_error = jd9365tx_touch_reg_write_u8(TP_POR_INIT_REG, 0x00);
                }
                if (last_error != ESP_OK) {
                    ESP_LOGW(TAG, "⚠️ %s 触摸软复位失败：%s",
                             jd9365tx_touch_access_name(), esp_err_to_name(last_error));
                    continue;
                }
                vTaskDelay(pdMS_TO_TICKS(100));
            }

            raw[0] = 0;
            raw[1] = 0;
            // 按厂家抓包读 4 字节，芯片 ID 取前 2 字节（小端）
            uint8_t id_frame[4] = {0};
            last_error = jd9365tx_touch_reg_read(TP_CHIP_ID_REG, id_frame, sizeof(id_frame));
            raw[0] = id_frame[0];
            raw[1] = id_frame[1];
            if (last_error != ESP_OK) {
                ESP_LOGW(TAG, "⚠️ %s 读取芯片 ID 失败：%s",
                         jd9365tx_touch_access_name(), esp_err_to_name(last_error));
                continue;
            }

            *chip_id = jd9365tx_touch_decode_chip_id(raw);
            ESP_LOGI(TAG, "🔍 %s%s：ID 原始字节 %02X %02X，解析值 0x%04X",
                     jd9365tx_touch_access_name(), recovery ? "（复位后）" : "",
                     raw[0], raw[1], *chip_id);
            if (*chip_id == TP_CHIP_ID) {
                return ESP_OK;
            }
        }
    }
    return last_error == ESP_OK ? ESP_ERR_INVALID_RESPONSE : last_error;
}

static uint16_t jd9365tx_scale_axis(uint16_t value, uint16_t source_size,
                                    uint16_t target_size)
{
    if (source_size <= 1 || target_size <= 1) {
        return value;
    }
    if (value >= source_size) {
        value = source_size - 1;
    }
    return (uint16_t)(((uint32_t)value * (target_size - 1) +
                       (source_size - 1) / 2) /
                      (source_size - 1));
}

// INT 下降沿 → 唤醒触摸任务（ISR 里只发通知，不碰 I2C）
static void IRAM_ATTR jd9365tx_touch_isr(void *arg)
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

// 报点格式（厂家抓包）：buf[0]=触点数，buf[3..4]=X，buf[5..6]=Y（均大端）。
// LVGL 指针设备只消费首点；多点扩展需厂家完整字段表。
static int jd9365tx_touch_parse(const uint8_t *buf, size_t len, tp_point_t *pts, int max_pts)
{
    if (!buf || !pts || len < TP_REPORT_HEADER_BYTES || max_pts < 1) {
        return -1;
    }

    const uint8_t point_count = buf[0];
    if (point_count == 0) {
        return 0;
    }
    if (point_count > TP_MAX_POINTS) {
        return -1;
    }

    const uint16_t raw_x = ((uint16_t)buf[3] << 8) | buf[4];
    const uint16_t raw_y = ((uint16_t)buf[5] << 8) | buf[6];
    if (raw_x == UINT16_MAX || raw_y == UINT16_MAX ||
        raw_x >= s_tp_native_x || raw_y >= s_tp_native_y) {
        return -1;
    }

    pts[0].x = jd9365tx_scale_axis(raw_x, s_tp_native_x, s_tp_display_x);
    pts[0].y = jd9365tx_scale_axis(raw_y, s_tp_native_y, s_tp_display_y);
    return 1;
}

static void jd9365tx_touch_task(void *arg)
{
    (void)arg;
    lcd_touch_recovery_t recovery = {0};
    uint8_t buf[TP_REPORT_BYTES];
    while (1) {
        // 正常由下降沿唤醒。100ms 超时只用于低电平兜底，不在 INT 空闲为高时读 I2C。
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

        memset(buf, 0, sizeof(buf));
        const esp_err_t rd = jd9365tx_touch_reg_read(TP_REPORT_REG, buf, sizeof(buf));
        if (rd != ESP_OK) {
            lcd_touch_recovery_mark_error(&recovery);
            if (++s_tp_read_error_count <= 5) {
                ESP_LOGW(TAG, "⚠️ 读取 JD9365TX 报点失败（%lu/5）：%s，INT=%d",
                         (unsigned long)s_tp_read_error_count,
                         esp_err_to_name(rd), gpio_get_level(s_tp_int_pin));
            }
            continue;
        }

        tp_point_t pts[TP_MAX_POINTS];
        const int n = jd9365tx_touch_parse(buf, sizeof(buf), pts, TP_MAX_POINTS);
        if (n < 0) {
            lcd_touch_recovery_mark_error(&recovery);
            if (s_tp_frame_log_count < 10) {
                ++s_tp_frame_log_count;
                ESP_LOGW(TAG,
                         "⚠️ 丢弃异常触摸帧 %lu：%02X %02X %02X %02X %02X %02X %02X %02X",
                         (unsigned long)s_tp_frame_log_count,
                         buf[0], buf[1], buf[2], buf[3],
                         buf[4], buf[5], buf[6], buf[7]);
            }
            continue;
        }

#if JD9365TX_TOUCH_DUMP
        if (s_tp_frame_log_count < 20) {
            ++s_tp_frame_log_count;
            ESP_LOGI(TAG,
                     "🔍 触摸帧 %lu：点数=%u raw=(%u,%u) 映射=(%u,%u) INT=%d",
                     (unsigned long)s_tp_frame_log_count, buf[0],
                     ((uint16_t)buf[3] << 8) | buf[4],
                     ((uint16_t)buf[5] << 8) | buf[6],
                     n > 0 ? pts[0].x : 0, n > 0 ? pts[0].y : 0,
                     gpio_get_level(s_tp_int_pin));
        }
#endif

        lcd_touch_recovery_mark_valid(&recovery);
        portENTER_CRITICAL(&s_tp_lock);
        s_tp_pressed = (n > 0);
        if (n > 0) {
            s_tp_cache = pts[0];
        }
        portEXIT_CRITICAL(&s_tp_lock);

        if (s_tp_indev) {
            if (lvgl_port_lock(0)) {
                lv_indev_read(s_tp_indev);
                lvgl_port_unlock();
            }
        }
    }
}

// LVGL 读回调：只取缓存，不碰 I2C
static void jd9365tx_touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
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

static void jd9365tx_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                                  uint32_t h_res, uint32_t v_res)
{
    s_tp_display_x = (uint16_t)h_res;
    s_tp_display_y = (uint16_t)v_res;
    s_tp_native_x = s_tp_display_x;
    s_tp_native_y = s_tp_display_y;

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

    // 全总线扫描（仅 probe，不写数据）：识别假应答与同总线器件
    {
        int n = 0;
        for (uint8_t a = 0x08; a <= 0x77; a++) {
            if (i2c_master_probe(s_tp_bus, a, 30) == ESP_OK) {
                ESP_LOGW(TAG, "🔍 I2C 应答 0x%02X%s", a,
                         a == TP_ADDR ? "（手册标称的触摸地址）" :
                         a == 0x34    ? "（AXP2101 PMIC，勿写）" : "");
                n++;
            }
        }
        ESP_LOGW(TAG, "🔍 SDA=%d/SCL=%d 共 %d 个地址应答%s",
                 pins->sda, pins->scl, n,
                 n > 8 ? "（数量异常，疑似总线悬空假应答）" : "");
    }

    // ⛔ 只认 0x68：同总线的 AXP2101(0x34) 被误写会切断整板供电（Brownout）
    if (i2c_master_probe(s_tp_bus, TP_ADDR, 100) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 触摸 0x%02X 无应答，跳过触摸（显示不受影响）；"
                      "请查 TCH_RESET_N(与 LCD 共用 IO%d) 与面板脚 25-28 接线",
                 TP_ADDR, pins->rst);
        i2c_del_master_bus(s_tp_bus);
        s_tp_bus = NULL;
        return;
    }

    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = TP_ADDR,
        .scl_speed_hz = TP_I2C_HZ,
    };
    if (i2c_master_bus_add_device(s_tp_bus, &dev_cfg, &s_tp_dev) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 触摸 I2C 设备挂载失败");
        i2c_del_master_bus(s_tp_bus);
        s_tp_bus = NULL;
        return;
    }

    s_tp_int_pin = pins->irq;

    uint8_t chip_id_data[2] = {0};
    uint16_t chip_id = 0;
    esp_err_t ret = jd9365tx_touch_detect_protocol(&chip_id, chip_id_data);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "❌ 所有厂家访问模式均未读到 JD9365TX 芯片 ID：%s",
                 esp_err_to_name(ret));
        goto err_release_i2c;
    }
    ESP_LOGI(TAG,
             "✅ Jadard 触摸协议已确认：%s，芯片 ID 0x%04X",
             jd9365tx_touch_access_name(), chip_id);

    // 显示已初始化，不再硬复位；用软复位 + Por Init 刷新 TP 固件参数
    ret = jd9365tx_touch_reg_write_u8(TP_SOFT_RESET_REG, 0xA5);
    if (ret == ESP_OK) {
        ret = jd9365tx_touch_reg_write_u8(TP_POR_INIT_REG, 0x00);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "❌ 刷新 JD9365TX 触摸固件参数失败：%s", esp_err_to_name(ret));
        goto err_release_i2c;
    }
    vTaskDelay(pdMS_TO_TICKS(200));   // 厂家要求复位后等 100~200ms 再读

    uint8_t resolution[4] = {0};
    ret = jd9365tx_touch_reg_read(TP_RESOLUTION_REG, resolution, sizeof(resolution));
    if (ret == ESP_OK) {
        const uint16_t native_x = ((uint16_t)resolution[1] << 8) | resolution[0];
        const uint16_t native_y = ((uint16_t)resolution[3] << 8) | resolution[2];
        if (native_x > 0 && native_x <= 8192 && native_y > 0 && native_y <= 8192) {
            s_tp_native_x = native_x;
            s_tp_native_y = native_y;
        } else {
            ESP_LOGW(TAG, "⚠️ 触摸固件分辨率无效：%u×%u，使用显示分辨率 %u×%u",
                     native_x, native_y, s_tp_display_x, s_tp_display_y);
        }
    } else {
        ESP_LOGW(TAG, "⚠️ 读取触摸分辨率失败：%s，使用显示分辨率 %u×%u",
                 esp_err_to_name(ret), s_tp_display_x, s_tp_display_y);
    }

    uint8_t fw_version[8] = {0};
    ret = jd9365tx_touch_reg_read(TP_FW_VERSION_REG, fw_version, sizeof(fw_version));
    if (ret == ESP_OK) {
        ESP_LOGI(TAG,
                 "📜 触摸固件版本原始值：%02X %02X %02X %02X %02X %02X %02X %02X，原生分辨率=%u×%u",
                 fw_version[0], fw_version[1], fw_version[2], fw_version[3],
                 fw_version[4], fw_version[5], fw_version[6], fw_version[7],
                 s_tp_native_x, s_tp_native_y);
    } else {
        ESP_LOGW(TAG, "⚠️ 读取触摸固件版本失败：%s", esp_err_to_name(ret));
    }

    // TCH_ATTN 低有效：配下降沿中断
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
    if (gpio_isr_handler_add(pins->irq, jd9365tx_touch_isr, NULL) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 注册触摸中断失败");
        goto err_release_i2c;
    }

    if (xTaskCreate(jd9365tx_touch_task, "jd9365tx_tp", 4096, NULL, 5, &s_tp_task) != pdPASS) {
        ESP_LOGW(TAG, "⚠️ 触摸任务创建失败");
        gpio_isr_handler_remove(pins->irq);
        goto err_release_i2c;
    }
    if (gpio_get_level(pins->irq) == 0) {
        xTaskNotifyGive(s_tp_task);
    }

    // ⚠️ LVGL API 必须在 lvgl_port 锁内调用，否则与渲染任务竞态
    if (lvgl_port_lock(0)) {
        s_tp_indev = lv_indev_create();
        lv_indev_set_type(s_tp_indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_mode(s_tp_indev, LV_INDEV_MODE_EVENT);
        lv_indev_set_read_cb(s_tp_indev, jd9365tx_touch_read_cb);
        lv_indev_set_display(s_tp_indev, disp);
        lvgl_port_unlock();
    }

#if JD9365TX_TOUCH_DUMP
    ESP_LOGW(TAG, "🔍 In-Cell 触摸已就绪（0x%02X, INT=IO%d），启用前 20 帧坐标日志",
             TP_ADDR, pins->irq);
#else
    ESP_LOGI(TAG, "✅ In-Cell 触摸已挂到 LVGL（0x%02X, INT=IO%d）", TP_ADDR, pins->irq);
#endif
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
// 面板描述（720x720，In-Cell 触摸）
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_jd9365tx_5_08in = {
    .name = "JD9365TX 5.08in",
    .h_res = JD9365TX_5_08IN_H_RES,
    .v_res = JD9365TX_5_08IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB565,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = jd9365tx_5_08in_lcd_init,
    .touch_attach = jd9365tx_touch_attach,
};

const lcd_panel_desc_t lcd_panel_jd9365tx_11_6in = {
    .name = "JD9365TX GXTI116-I4024E30A-01 11.6in",
    .h_res = JD9365TX_11_6IN_H_RES,
    .v_res = JD9365TX_11_6IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB888,
    .init_rotation = LV_DISPLAY_ROTATION_90,
    .task_stack = 16384,
    .lcd_init = jd9365tx_11_6in_lcd_init,
    .touch_attach = jd9365tx_touch_attach,
};
