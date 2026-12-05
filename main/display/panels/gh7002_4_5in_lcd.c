// -*- coding: utf-8 -*-
// GH7002-01 4.5 寸 1024x768 MIPI-DSI（海量视界 HL045SG001-M / 模组 ZH043IA-02A，IPS 常黑，RGB888，无触摸）。
//
// 初始化序列来自厂家文件《GH7002-01+CTC4.3-ZH043IA-02A_MIPI_20250820.txt》第 17～238 行
// （跳过第 68～105 行注释掉的 G2.5 段，严禁包含第 253～290 行 OTP 烧录段），
// 由脚本逐条转换生成：158 条 Generic Short Write (0x23) + 2 条 DCS Short Write (0x05)。
// Page 8 0x20=0x80（auto LANE）保留原值，自动适配 ESP32-P4 2-Lane MIPI-DSI。
//
// 时序来源（厂家文件头部）：
//   HSA/HBP/HFP = 80/80/90（htotal = 1274），VSA/VBP/VFP = 8/8/16（vtotal = 800）；
//   DPI 时钟取 PLL_F240M 整数分频 60MHz（240/4），标称刷新率 = 60MHz / (1274 x 800) ≈ 58.87Hz；
//   2-Lane RGB888 有效像素带宽 = 60MHz x 24bpp / 2lane = 720Mbps/lane，取 900Mbps/lane 留足余量。

#include "gh7002_4_5in_lcd.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_commands.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/mipi_dsi_hal.h"
#include "lcd_panel.h"

static const char *TAG = "gh7002_4_5in";
static esp_ldo_channel_handle_t s_phy_ldo;
static mipi_dsi_hal_context_t *s_dsi_hal;

// ESP-IDF 6.1 的 DSI 总线私有前缀（适配 ESP-IDF 6.1，升级 IDF 时须复核 esp_lcd/dsi/mipi_dsi_priv.h 布局）。
// Generic 短写目前需经 HAL 发送，写入无面板接收确认。
typedef struct {
    int bus_id;
    mipi_dsi_hal_context_t hal;
} gh7002_dsi_bus_prefix_t;

#define GH7002_DPI_CLK_MHZ   60
#define GH7002_LANE_MBPS     900
#define GH7002_HSA           80
#define GH7002_HBP           80
#define GH7002_HFP           90
#define GH7002_VSA           8
#define GH7002_VBP           8
#define GH7002_VFP           16

typedef struct {
    mipi_dsi_data_type_t data_type;
    uint8_t reg;
    uint8_t val;
    uint16_t delay_ms;
} gh7002_init_cmd_t;

// 逐条转换自《GH7002-01+CTC4.3-ZH043IA-02A_MIPI_20250820.txt》（158 条 Generic + 2 条 DCS）
static const gh7002_init_cmd_t lcd_init_cmds[] = {
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0xEE, 0x01, 0},  // ENTER PAGE1
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0xEA, 0x07, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0xEB, 0x12, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0A, 0x5E, 0},  // vcom
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x13, 0x14, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x17, 0x35, 0},  // vddd
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x1D, 0x33, 0},  // vghpump
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x21, 0x01, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x28, 0x28, 0},  // 16V
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x29, 0x18, 0},  // -11V
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x2A, 0x63, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x2F, 0xF3, 0},  // pwr en
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0xEE, 0x02, 0},  // ENTER PAGE2
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x39, 0xA9, 0},  // VSPNR=5.1V
    // G2.2
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x00, 0x00, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x01, 0x0D, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x02, 0x12, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x03, 0x08, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x04, 0x0E, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x05, 0x30, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x06, 0x0B, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x07, 0x0E, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x08, 0x0F, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x09, 0x0E, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0A, 0x11, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0B, 0x4E, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0C, 0x14, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0D, 0x1A, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0E, 0x2F, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0F, 0x36, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x10, 0x3F, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x20, 0x00, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x21, 0x0D, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x22, 0x12, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x23, 0x08, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x24, 0x0E, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x25, 0x30, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x26, 0x0B, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x27, 0x0E, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x28, 0x0F, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x29, 0x0E, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x2A, 0x11, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x2B, 0x4E, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x2C, 0x14, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x2D, 0x1A, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x2E, 0x2F, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x2F, 0x36, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x30, 0x3F, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0xEE, 0x04, 0},  // ENTER PAGE4
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x00, 0x05, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x01, 0x01, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x02, 0x80, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x03, 0x04, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x04, 0x00, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x06, 0x06, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x07, 0x05, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x08, 0x1A, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x09, 0x20, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0A, 0x0E, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0B, 0x00, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x20, 0x40, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x24, 0x08, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0xEE, 0x05, 0},  // ENTER PAGE5
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x00, 0x01, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x01, 0x09, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x02, 0x05, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x03, 0x05, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x07, 0x05, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x08, 0x0D, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x09, 0x00, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0A, 0x12, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0B, 0x14, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0C, 0x66, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x10, 0x03, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x11, 0x07, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x12, 0x05, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x13, 0x05, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x19, 0x12, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x1A, 0xF6, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x40, 0x55, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x41, 0x00, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x43, 0x03, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x44, 0x01, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x45, 0x81, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x46, 0x06, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x47, 0x00, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0xEE, 0x06, 0},  // PAGE6 GIP back
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x00, 0x45, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x02, 0x01, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x04, 0x88, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x06, 0xCD, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x08, 0xEF, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x09, 0xCD, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0A, 0xAB, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0B, 0x89, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0C, 0x67, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0D, 0x45, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0E, 0x23, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0F, 0x01, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0xEE, 0x07, 0},  // PAGE7 GIP LEFT/RIGHT
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x00, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x01, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x02, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x03, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x04, 0x0D, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x05, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x06, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x07, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x08, 0x08, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x09, 0x10, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0A, 0x12, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0B, 0x14, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0C, 0x16, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0D, 0x18, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0E, 0x1A, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x0F, 0x1C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x10, 0x1E, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x11, 0x04, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x12, 0x00, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x13, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x14, 0x0C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x15, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x20, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x21, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x22, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x23, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x24, 0x0D, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x25, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x26, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x27, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x28, 0x08, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x29, 0x11, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x2A, 0x13, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x2B, 0x15, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x2C, 0x17, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x2D, 0x19, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x2E, 0x1B, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x2F, 0x1D, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x30, 0x1F, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x31, 0x05, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x32, 0x01, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x33, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x34, 0x0C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x35, 0x3C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0xEE, 0x08, 0},  // PAGE8
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x10, 0x00, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x12, 0xDC, 0},  // VDDH
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x13, 0x1C, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x17, 0x23, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x18, 0x20, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x20, 0x80, 0},  // auto LANE
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0xEE, 0x0F, 0},  // PAGEF
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x00, 0x01, 0},  // dual gate en
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x01, 0x00, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0xEE, 0x00, 0},  // ENTER PAGE0
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0xEA, 0x00, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0xEB, 0x00, 0},
    {MIPI_DSI_DT_GENERIC_SHORT_WRITE_2, 0x36, 0x00, 0},
    {MIPI_DSI_DT_DCS_SHORT_WRITE_0, 0x11, 0x00, 600},   // sleep out
    {MIPI_DSI_DT_DCS_SHORT_WRITE_0, 0x29, 0x00, 20},    // display on
};

static esp_err_t gh7002_send_init(esp_lcd_panel_io_handle_t io)
{
    ESP_RETURN_ON_FALSE(s_dsi_hal, ESP_ERR_INVALID_STATE, TAG, "GH7002 Generic 接口未就绪");
    size_t gen_cnt = 0;
    size_t dcs_cnt = 0;
    for (size_t i = 0; i < sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]); ++i) {
        const gh7002_init_cmd_t *entry = &lcd_init_cmds[i];
        if (entry->data_type == MIPI_DSI_DT_GENERIC_SHORT_WRITE_2) {
            const uint16_t header_data = (uint16_t)entry->reg | ((uint16_t)entry->val << 8);
            mipi_dsi_hal_host_gen_write_short_packet(s_dsi_hal, 0,
                                                     MIPI_DSI_DT_GENERIC_SHORT_WRITE_2,
                                                     header_data);
            ++gen_cnt;
        } else {
            ESP_RETURN_ON_FALSE(entry->data_type == MIPI_DSI_DT_DCS_SHORT_WRITE_0,
                                ESP_ERR_INVALID_ARG, TAG,
                                "GH7002 命令类型无效，序号=%u", (unsigned)i);
            ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, entry->reg, NULL, 0),
                                TAG, "GH7002 DCS 命令发送失败，序号=%u，命令=0x%02X",
                                (unsigned)i, entry->reg);
            ++dcs_cnt;
        }
        if (entry->delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(entry->delay_ms));
        }
    }
    ESP_LOGI(TAG, "GH7002-01 初始化序列发送完成（%u 条 Generic + %u 条 DCS）",
             (unsigned)gen_cnt, (unsigned)dcs_cnt);
    return ESP_OK;
}

static esp_err_t gh7002_4_5in_lcd_init(gpio_num_t rst, gpio_num_t bl,
                                      const lcd_touch_pins_t *touch_pins,
                                      esp_lcd_panel_handle_t *out_panel,
                                      esp_lcd_panel_handle_t *out_ctrl,
                                      esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;
    ESP_RETURN_ON_FALSE(out_panel, ESP_ERR_INVALID_ARG, TAG, "面板输出参数为空");
    ESP_RETURN_ON_FALSE(!s_phy_ldo, ESP_ERR_INVALID_STATE, TAG, "GH7002 已初始化");
    *out_panel = NULL;
    if (out_ctrl) *out_ctrl = NULL;
    if (out_io) *out_io = NULL;

    esp_err_t ret = ESP_OK;
    esp_lcd_dsi_bus_handle_t bus = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;

    const gpio_config_t gpio_cfg = {
        .pin_bit_mask = (1ULL << rst) | (1ULL << bl),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&gpio_cfg), TAG, "配置 GH7002 复位与背光失败");
    ESP_GOTO_ON_ERROR(gpio_set_level(bl, 0), fail, TAG, "关闭 GH7002 背光失败");
    ESP_GOTO_ON_ERROR(gpio_set_level(rst, 0), fail, TAG, "拉低 GH7002 复位失败");

    const esp_ldo_channel_config_t ldo_cfg = {.chan_id = 3, .voltage_mv = 2500};
    ESP_GOTO_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &s_phy_ldo), fail, TAG,
                      "申请 DSI PHY 电源失败");

    const esp_lcd_dsi_bus_config_t bus_cfg = {
        .bus_id = 0,
        .num_data_lanes = 2,
        .phy_clk_src = 0,
        .lane_bit_rate_mbps = GH7002_LANE_MBPS,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_dsi_bus(&bus_cfg, &bus), fail, TAG, "创建 GH7002 DSI 总线失败");
    s_dsi_hal = &((gh7002_dsi_bus_prefix_t *)bus)->hal;

    const esp_lcd_dbi_io_config_t io_cfg = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &io_cfg, &io), fail, TAG, "创建 GH7002 DBI IO 失败");

    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_GOTO_ON_ERROR(gpio_set_level(rst, 1), fail, TAG, "释放 GH7002 复位失败");
    vTaskDelay(pdMS_TO_TICKS(120));

    uint8_t id[3] = {0};
    const esp_err_t id_ret = esp_lcd_panel_io_rx_param(io, 0x04, id, sizeof(id));
    if (id_ret == ESP_OK) {
        ESP_LOGI(TAG, "🔍 LCD ID: %02X %02X %02X", id[0], id[1], id[2]);
    } else {
        ESP_LOGW(TAG, "⚠️ LCD ID 回读失败，继续初始化：%s", esp_err_to_name(id_ret));
    }

    ESP_GOTO_ON_ERROR(gh7002_send_init(io), fail, TAG, "GH7002 初始化命令失败");

    const esp_lcd_dpi_panel_config_t dpi_cfg = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = GH7002_DPI_CLK_MHZ,
        .in_color_format = LCD_COLOR_FMT_RGB888,
        .out_color_format = LCD_COLOR_FMT_RGB888,
        .num_fbs = 2,
        .video_timing = {
            .h_size = GH7002_4_5IN_H_RES,
            .v_size = GH7002_4_5IN_V_RES,
            .hsync_pulse_width = GH7002_HSA,
            .hsync_back_porch = GH7002_HBP,
            .hsync_front_porch = GH7002_HFP,
            .vsync_pulse_width = GH7002_VSA,
            .vsync_back_porch = GH7002_VBP,
            .vsync_front_porch = GH7002_VFP,
        },
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_dpi(bus, &dpi_cfg, &panel), fail, TAG, "创建 GH7002 DPI 面板失败");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(panel), fail, TAG, "启动 GH7002 视频流失败");
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_GOTO_ON_ERROR(gpio_set_level(bl, 1), fail, TAG, "开启 GH7002 背光失败");

    *out_panel = panel;
    if (out_ctrl) *out_ctrl = panel;
    if (out_io) *out_io = io;
    ESP_LOGI(TAG, "✅ GH7002-01(4.5in HL045SG001-M) 就绪：%dx%d RGB888，2 Lane/%dMbps，DPI=%dMHz≈%.2fHz，无触摸",
             GH7002_4_5IN_H_RES, GH7002_4_5IN_V_RES, GH7002_LANE_MBPS, GH7002_DPI_CLK_MHZ,
             GH7002_DPI_CLK_MHZ * 1000000.0 /
                 ((GH7002_4_5IN_H_RES + GH7002_HSA + GH7002_HBP + GH7002_HFP) *
                  (GH7002_4_5IN_V_RES + GH7002_VSA + GH7002_VBP + GH7002_VFP)));
    return ESP_OK;

fail:
    gpio_set_level(bl, 0);
    gpio_set_level(rst, 0);
    if (panel) esp_lcd_panel_del(panel);
    if (io) esp_lcd_panel_io_del(io);
    if (bus) esp_lcd_del_dsi_bus(bus);
    s_dsi_hal = NULL;
    if (s_phy_ldo) {
        esp_ldo_release_channel(s_phy_ldo);
        s_phy_ldo = NULL;
    }
    return ret;
}

const lcd_panel_desc_t lcd_panel_gh7002_4_5in = {
    .name = "GH7002 4.5in HL045SG001-M",
    .video_id = "gh7002_4_5in",
    .h_res = GH7002_4_5IN_H_RES,
    .v_res = GH7002_4_5IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB888,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = gh7002_4_5in_lcd_init,
    .touch_attach = NULL,
};
