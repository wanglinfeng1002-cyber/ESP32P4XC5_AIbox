// GX076-30MB-A1（不带 F）：800x800、ILI9881C，与 GX076F/HX8279 分开适配。
#include "ili9881c_7_6in_lcd.h"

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
#include "lcd_touch_gt911.h"

static const char *TAG = "ili9881c_7_6in";
static esp_ldo_channel_handle_t s_phy_ldo;
static mipi_dsi_hal_context_t *s_dsi_hal;

// ESP-IDF 6.1 的 DSI 总线私有前缀，已核对 esp_lcd/dsi/mipi_dsi_priv.h。
// Generic 写目前需经 HAL；升级 IDF 时必须复核前缀布局和 API，写入无面板接收确认。
typedef struct {
    int bus_id;
    mipi_dsi_hal_context_t hal;
} ili9881c_dsi_bus_prefix_t;

// GX076-30MB-A1 手册未给出像素时钟和前后肩；以下为待实机验证的初始时序。
// 40MHz/(850*850)≈55.36Hz，RGB888 像素流约 480Mbps/Lane。
// 800Mbps 低于模组手册给出的 2 Lane RGB888 上限 850Mbps。
#define ILI9881C_DPI_CLK_MHZ 40
#define ILI9881C_LANE_MBPS   800
#define ILI9881C_HSA 10
#define ILI9881C_HBP 20
#define ILI9881C_HFP 20
#define ILI9881C_VSA 10
#define ILI9881C_VBP 20
#define ILI9881C_VFP 20

typedef struct {
    uint8_t data_type;
    uint8_t size;
    uint8_t data[4];
    uint16_t delay_ms;
} ili9881c_init_cmd_t;

// 逐条转换自用户提供的 7.5_initial.txt：4 条 Generic 长包、191 条 DCS 单参数、2 条 DCS 无参数。
// 0x05 行末的 0x00 是源格式占位，不作为 DCS 参数发送；两次 120ms 延时保留。
static const ili9881c_init_cmd_t lcd_init_cmds[] = {
    {0x29, 4, {0xFF, 0x98, 0x81, 0x03}, 0},
    {0x15, 2, {0x01, 0x00}, 0},
    {0x15, 2, {0x02, 0x00}, 0},
    {0x15, 2, {0x03, 0x53}, 0},
    {0x15, 2, {0x04, 0xD3}, 0},
    {0x15, 2, {0x05, 0x00}, 0},
    {0x15, 2, {0x06, 0x0D}, 0},
    {0x15, 2, {0x07, 0x08}, 0},
    {0x15, 2, {0x08, 0x00}, 0},
    {0x15, 2, {0x09, 0x00}, 0},
    {0x15, 2, {0x0A, 0x00}, 0},
    {0x15, 2, {0x0B, 0x00}, 0},
    {0x15, 2, {0x0C, 0x00}, 0},
    {0x15, 2, {0x0D, 0x00}, 0},
    {0x15, 2, {0x0E, 0x00}, 0},
    {0x15, 2, {0x0F, 0x28}, 0},
    {0x15, 2, {0x10, 0x28}, 0},
    {0x15, 2, {0x11, 0x00}, 0},
    {0x15, 2, {0x12, 0x00}, 0},
    {0x15, 2, {0x13, 0x00}, 0},
    {0x15, 2, {0x14, 0x00}, 0},
    {0x15, 2, {0x15, 0x00}, 0},
    {0x15, 2, {0x16, 0x00}, 0},
    {0x15, 2, {0x17, 0x00}, 0},
    {0x15, 2, {0x18, 0x00}, 0},
    {0x15, 2, {0x19, 0x00}, 0},
    {0x15, 2, {0x1A, 0x00}, 0},
    {0x15, 2, {0x1B, 0x00}, 0},
    {0x15, 2, {0x1C, 0x00}, 0},
    {0x15, 2, {0x1D, 0x00}, 0},
    {0x15, 2, {0x1E, 0x40}, 0},
    {0x15, 2, {0x1F, 0x80}, 0},
    {0x15, 2, {0x20, 0x06}, 0},
    {0x15, 2, {0x21, 0x01}, 0},
    {0x15, 2, {0x22, 0x00}, 0},
    {0x15, 2, {0x23, 0x00}, 0},
    {0x15, 2, {0x24, 0x00}, 0},
    {0x15, 2, {0x25, 0x00}, 0},
    {0x15, 2, {0x26, 0x00}, 0},
    {0x15, 2, {0x27, 0x00}, 0},
    {0x15, 2, {0x28, 0x33}, 0},
    {0x15, 2, {0x29, 0x33}, 0},
    {0x15, 2, {0x2A, 0x00}, 0},
    {0x15, 2, {0x2B, 0x00}, 0},
    {0x15, 2, {0x2C, 0x00}, 0},
    {0x15, 2, {0x2D, 0x00}, 0},
    {0x15, 2, {0x2E, 0x00}, 0},
    {0x15, 2, {0x2F, 0x00}, 0},
    {0x15, 2, {0x30, 0x00}, 0},
    {0x15, 2, {0x31, 0x00}, 0},
    {0x15, 2, {0x32, 0x00}, 0},
    {0x15, 2, {0x33, 0x00}, 0},
    {0x15, 2, {0x34, 0x03}, 0},
    {0x15, 2, {0x35, 0x00}, 0},
    {0x15, 2, {0x36, 0x00}, 0},
    {0x15, 2, {0x37, 0x00}, 0},
    {0x15, 2, {0x38, 0x96}, 0},
    {0x15, 2, {0x39, 0x00}, 0},
    {0x15, 2, {0x3A, 0x00}, 0},
    {0x15, 2, {0x3B, 0x00}, 0},
    {0x15, 2, {0x3C, 0x00}, 0},
    {0x15, 2, {0x3D, 0x00}, 0},
    {0x15, 2, {0x3E, 0x00}, 0},
    {0x15, 2, {0x3F, 0x00}, 0},
    {0x15, 2, {0x40, 0x00}, 0},
    {0x15, 2, {0x41, 0x00}, 0},
    {0x15, 2, {0x42, 0x00}, 0},
    {0x15, 2, {0x43, 0x00}, 0},
    {0x15, 2, {0x44, 0x00}, 0},
    {0x15, 2, {0x50, 0x00}, 0},
    {0x15, 2, {0x51, 0x23}, 0},
    {0x15, 2, {0x52, 0x45}, 0},
    {0x15, 2, {0x53, 0x67}, 0},
    {0x15, 2, {0x54, 0x89}, 0},
    {0x15, 2, {0x55, 0xAB}, 0},
    {0x15, 2, {0x56, 0x01}, 0},
    {0x15, 2, {0x57, 0x23}, 0},
    {0x15, 2, {0x58, 0x45}, 0},
    {0x15, 2, {0x59, 0x67}, 0},
    {0x15, 2, {0x5A, 0x89}, 0},
    {0x15, 2, {0x5B, 0xAB}, 0},
    {0x15, 2, {0x5C, 0xCD}, 0},
    {0x15, 2, {0x5D, 0xEF}, 0},
    {0x15, 2, {0x5E, 0x00}, 0},
    {0x15, 2, {0x5F, 0x08}, 0},
    {0x15, 2, {0x60, 0x08}, 0},
    {0x15, 2, {0x61, 0x06}, 0},
    {0x15, 2, {0x62, 0x06}, 0},
    {0x15, 2, {0x63, 0x01}, 0},
    {0x15, 2, {0x64, 0x01}, 0},
    {0x15, 2, {0x65, 0x00}, 0},
    {0x15, 2, {0x66, 0x00}, 0},
    {0x15, 2, {0x67, 0x02}, 0},
    {0x15, 2, {0x68, 0x15}, 0},
    {0x15, 2, {0x69, 0x15}, 0},
    {0x15, 2, {0x6A, 0x14}, 0},
    {0x15, 2, {0x6B, 0x14}, 0},
    {0x15, 2, {0x6C, 0x0D}, 0},
    {0x15, 2, {0x6D, 0x0D}, 0},
    {0x15, 2, {0x6E, 0x0C}, 0},
    {0x15, 2, {0x6F, 0x0C}, 0},
    {0x15, 2, {0x70, 0x0F}, 0},
    {0x15, 2, {0x71, 0x0F}, 0},
    {0x15, 2, {0x72, 0x0E}, 0},
    {0x15, 2, {0x73, 0x0E}, 0},
    {0x15, 2, {0x74, 0x02}, 0},
    {0x15, 2, {0x75, 0x08}, 0},
    {0x15, 2, {0x76, 0x08}, 0},
    {0x15, 2, {0x77, 0x06}, 0},
    {0x15, 2, {0x78, 0x06}, 0},
    {0x15, 2, {0x79, 0x01}, 0},
    {0x15, 2, {0x7A, 0x01}, 0},
    {0x15, 2, {0x7B, 0x00}, 0},
    {0x15, 2, {0x7C, 0x00}, 0},
    {0x15, 2, {0x7D, 0x02}, 0},
    {0x15, 2, {0x7E, 0x15}, 0},
    {0x15, 2, {0x7F, 0x15}, 0},
    {0x15, 2, {0x80, 0x14}, 0},
    {0x15, 2, {0x81, 0x14}, 0},
    {0x15, 2, {0x82, 0x0D}, 0},
    {0x15, 2, {0x83, 0x0D}, 0},
    {0x15, 2, {0x84, 0x0C}, 0},
    {0x15, 2, {0x85, 0x0C}, 0},
    {0x15, 2, {0x86, 0x0F}, 0},
    {0x15, 2, {0x87, 0x0F}, 0},
    {0x15, 2, {0x88, 0x0E}, 0},
    {0x15, 2, {0x89, 0x0E}, 0},
    {0x15, 2, {0x8A, 0x02}, 0},
    {0x29, 4, {0xFF, 0x98, 0x81, 0x04}, 0},
    {0x15, 2, {0xC5, 0x3A}, 0},
    {0x15, 2, {0x6E, 0x2B}, 0},
    {0x15, 2, {0x6F, 0x37}, 0},
    {0x15, 2, {0x3A, 0x24}, 0},
    {0x15, 2, {0x8D, 0x1A}, 0},
    {0x15, 2, {0x87, 0xBA}, 0},
    {0x15, 2, {0xB2, 0xD1}, 0},
    {0x15, 2, {0x88, 0x0B}, 0},
    {0x15, 2, {0x38, 0x01}, 0},
    {0x15, 2, {0x39, 0x00}, 0},
    {0x15, 2, {0xB5, 0x02}, 0},
    {0x15, 2, {0x31, 0x25}, 0},
    {0x15, 2, {0x3B, 0x98}, 0},
    {0x29, 4, {0xFF, 0x98, 0x81, 0x01}, 0},
    {0x15, 2, {0x22, 0x0A}, 0},
    {0x15, 2, {0x2E, 0x50}, 0},
    {0x15, 2, {0x31, 0x00}, 0},
    {0x15, 2, {0x53, 0x3D}, 0},
    {0x15, 2, {0x55, 0x3D}, 0},
    {0x15, 2, {0x50, 0x85}, 0},
    {0x15, 2, {0x51, 0x80}, 0},
    {0x15, 2, {0x60, 0x06}, 0},
    {0x15, 2, {0x62, 0x20}, 0},
    {0x15, 2, {0xA0, 0x00}, 0},
    {0x15, 2, {0xA1, 0x21}, 0},
    {0x15, 2, {0xA2, 0x35}, 0},
    {0x15, 2, {0xA3, 0x19}, 0},
    {0x15, 2, {0xA4, 0x1E}, 0},
    {0x15, 2, {0xA5, 0x33}, 0},
    {0x15, 2, {0xA6, 0x27}, 0},
    {0x15, 2, {0xA7, 0x26}, 0},
    {0x15, 2, {0xA8, 0xAF}, 0},
    {0x15, 2, {0xA9, 0x1B}, 0},
    {0x15, 2, {0xAA, 0x27}, 0},
    {0x15, 2, {0xAB, 0x8D}, 0},
    {0x15, 2, {0xAC, 0x1A}, 0},
    {0x15, 2, {0xAD, 0x1B}, 0},
    {0x15, 2, {0xAE, 0x50}, 0},
    {0x15, 2, {0xAF, 0x26}, 0},
    {0x15, 2, {0xB0, 0x2B}, 0},
    {0x15, 2, {0xB1, 0x54}, 0},
    {0x15, 2, {0xB2, 0x5E}, 0},
    {0x15, 2, {0xB3, 0x23}, 0},
    {0x15, 2, {0xC0, 0x00}, 0},
    {0x15, 2, {0xC1, 0x21}, 0},
    {0x15, 2, {0xC2, 0x35}, 0},
    {0x15, 2, {0xC3, 0x19}, 0},
    {0x15, 2, {0xC4, 0x1E}, 0},
    {0x15, 2, {0xC5, 0x33}, 0},
    {0x15, 2, {0xC6, 0x27}, 0},
    {0x15, 2, {0xC7, 0x26}, 0},
    {0x15, 2, {0xC8, 0xAF}, 0},
    {0x15, 2, {0xC9, 0x1B}, 0},
    {0x15, 2, {0xCA, 0x27}, 0},
    {0x15, 2, {0xCB, 0x8D}, 0},
    {0x15, 2, {0xCC, 0x1A}, 0},
    {0x15, 2, {0xCD, 0x1B}, 0},
    {0x15, 2, {0xCE, 0x50}, 0},
    {0x15, 2, {0xCF, 0x26}, 0},
    {0x15, 2, {0xD0, 0x2B}, 0},
    {0x15, 2, {0xD1, 0x54}, 0},
    {0x15, 2, {0xD2, 0x5E}, 0},
    {0x15, 2, {0xD3, 0x23}, 0},
    {0x29, 4, {0xFF, 0x98, 0x81, 0x00}, 0},
    {0x15, 2, {0x35, 0x00}, 0},
    {0x15, 2, {0x36, 0x03}, 0},
    {0x05, 1, {0x11}, 120},
    {0x05, 1, {0x29}, 120},
};
_Static_assert(sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]) == 197, "ILI9881C 参数条数必须为 197");

static esp_err_t ili9881c_send_init(esp_lcd_panel_io_handle_t io)
{
    ESP_RETURN_ON_FALSE(s_dsi_hal, ESP_ERR_INVALID_STATE, TAG, "ILI9881C Generic 接口未就绪");
    uint8_t page = 0;
    for (size_t i = 0; i < sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]); ++i) {
        const ili9881c_init_cmd_t *entry = &lcd_init_cmds[i];
        if (entry->data_type == MIPI_DSI_DT_GENERIC_LONG_WRITE) {
            mipi_dsi_hal_host_gen_write_long_packet(s_dsi_hal, 0, MIPI_DSI_DT_GENERIC_LONG_WRITE,
                                                   entry->data, entry->size);
            page = entry->data[3];
            if (page == 0x01) {
                // ILI9881C v092 第 207 页：Page1/B7 bit1 使能软件 Lane 选择，bit0=1 选 2 Lane。
                // 此值依据 ILI9881C 手册独立核对，不能把 HX8279 的其他寄存器混入本表。
                const uint8_t lane = 0x03;
                ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0xB7, &lane, 1),
                                    TAG, "ILI9881C 设置 2 Lane 失败");
            }
        } else {
            ESP_RETURN_ON_FALSE(entry->data_type == MIPI_DSI_DT_DCS_SHORT_WRITE_0 ||
                                entry->data_type == MIPI_DSI_DT_DCS_SHORT_WRITE_1,
                                ESP_ERR_INVALID_ARG, TAG, "ILI9881C 参数表包类型无效，序号=%u", (unsigned)i);
            ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, entry->data[0],
                                entry->size > 1 ? &entry->data[1] : NULL, entry->size - 1),
                                TAG, "ILI9881C 命令发送失败，序号=%u，命令=0x%02X",
                                (unsigned)i, entry->data[0]);
        }
        if (entry->delay_ms) vTaskDelay(pdMS_TO_TICKS(entry->delay_ms));
    }
    ESP_LOGI(TAG, "ILI9881C 已恢复 197 条原始参数及 Page1/B7=03，Page1/22=0A，LVGL 使用 PPA 硬件旋转 180°");
    return ESP_OK;
}

static esp_err_t ili9881c_lcd_init(gpio_num_t rst, gpio_num_t bl,
                                const lcd_touch_pins_t *touch_pins,
                                esp_lcd_panel_handle_t *out_panel,
                                esp_lcd_panel_handle_t *out_ctrl,
                                esp_lcd_panel_io_handle_t *out_io)
{
    ESP_RETURN_ON_FALSE(!touch_pins || GPIO_IS_VALID_OUTPUT_GPIO(touch_pins->irq),
                        ESP_ERR_INVALID_ARG, TAG, "GT911 INT 引脚无效");
    ESP_RETURN_ON_FALSE(out_panel, ESP_ERR_INVALID_ARG, TAG, "面板输出参数为空");
    ESP_RETURN_ON_FALSE(!s_phy_ldo, ESP_ERR_INVALID_STATE, TAG, "ILI9881C 已初始化");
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
    ESP_RETURN_ON_ERROR(gpio_config(&gpio_cfg), TAG, "配置 ILI9881C 复位与背光失败");
    ESP_GOTO_ON_ERROR(gpio_set_level(bl, 0), fail, TAG, "关闭 ILI9881C 背光失败");
    ESP_GOTO_ON_ERROR(gpio_set_level(rst, 0), fail, TAG, "拉低 ILI9881C 复位失败");
    if (touch_pins) {
        // P4X 的 GX076 触摸款共用 GPIO26 复位。复位上升沿保持 INT 低，选择 0x5D。
        ESP_GOTO_ON_ERROR(gpio_set_level(touch_pins->irq, 0), fail, TAG, "GT911 INT 拉低失败");
        ESP_GOTO_ON_ERROR(gpio_set_direction(touch_pins->irq, GPIO_MODE_OUTPUT), fail, TAG, "GT911 地址选择失败");
    }
    const esp_ldo_channel_config_t ldo_cfg = {.chan_id = 3, .voltage_mv = 2500};
    ESP_GOTO_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &s_phy_ldo), fail, TAG,
                      "申请 DSI PHY 电源失败");
    const esp_lcd_dsi_bus_config_t bus_cfg = {
        .bus_id = 0,
        .num_data_lanes = 2,
        // IDF 6.1 用 0 按芯片修订选择 PHY 参考时钟，兼容本仓库 v1.x/v3.x 配置。
        .phy_clk_src = 0,
        .lane_bit_rate_mbps = ILI9881C_LANE_MBPS,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_dsi_bus(&bus_cfg, &bus), fail, TAG, "创建 ILI9881C DSI 总线失败");
    s_dsi_hal = &((ili9881c_dsi_bus_prefix_t *)bus)->hal;
    const esp_lcd_dbi_io_config_t io_cfg = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &io_cfg, &io), fail, TAG, "创建 ILI9881C DBI IO 失败");
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_GOTO_ON_ERROR(gpio_set_level(rst, 1), fail, TAG, "释放 ILI9881C 复位失败");
    vTaskDelay(pdMS_TO_TICKS(120));
    if (touch_pins) {
        ESP_GOTO_ON_ERROR(gpio_set_direction(touch_pins->irq, GPIO_MODE_INPUT), fail, TAG, "GT911 INT 释放失败");
    }
    ESP_GOTO_ON_ERROR(ili9881c_send_init(io), fail, TAG, "ILI9881C 初始化命令失败");
    const esp_lcd_dpi_panel_config_t dpi_cfg = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = ILI9881C_DPI_CLK_MHZ,
        .in_color_format = LCD_COLOR_FMT_RGB888,
        .out_color_format = LCD_COLOR_FMT_RGB888,
        .num_fbs = 2,
        .video_timing = {
            .h_size = ILI9881C_7_6IN_H_RES,
            .v_size = ILI9881C_7_6IN_V_RES,
            .hsync_pulse_width = ILI9881C_HSA,
            .hsync_back_porch = ILI9881C_HBP,
            .hsync_front_porch = ILI9881C_HFP,
            .vsync_pulse_width = ILI9881C_VSA,
            .vsync_back_porch = ILI9881C_VBP,
            .vsync_front_porch = ILI9881C_VFP,
        },
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_dpi(bus, &dpi_cfg, &panel), fail, TAG, "创建 ILI9881C DPI 面板失败");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(panel), fail, TAG, "启动 ILI9881C 视频流失败");
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_GOTO_ON_ERROR(gpio_set_level(bl, 1), fail, TAG, "开启 ILI9881C 背光失败");
    *out_panel = panel;
    // DPI 句柄用于帧缓冲接口；供应商控制命令经 out_io 发送。
    if (out_ctrl) *out_ctrl = panel;
    if (out_io) *out_io = io;
    ESP_LOGI(TAG, "GX076-30MB-A1 就绪：800x800 RGB888，%s，2 Lane/%dMbps，DPI=%dMHz≈%.2fHz",
             touch_pins ? "触摸 GT911" : "无触摸", ILI9881C_LANE_MBPS, ILI9881C_DPI_CLK_MHZ,
             ILI9881C_DPI_CLK_MHZ * 1000000.0 /
                 ((ILI9881C_7_6IN_H_RES + ILI9881C_HSA + ILI9881C_HBP + ILI9881C_HFP) *
                  (ILI9881C_7_6IN_V_RES + ILI9881C_VSA + ILI9881C_VBP + ILI9881C_VFP)));
    return ESP_OK;

fail:
    if (touch_pins) gpio_set_direction(touch_pins->irq, GPIO_MODE_INPUT);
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

static esp_err_t ili9881c_no_touch_init(gpio_num_t rst, gpio_num_t bl,
                                        const lcd_touch_pins_t *unused,
                                        esp_lcd_panel_handle_t *out_panel,
                                        esp_lcd_panel_handle_t *out_ctrl,
                                        esp_lcd_panel_io_handle_t *out_io)
{
    (void)unused;
    return ili9881c_lcd_init(rst, bl, NULL, out_panel, out_ctrl, out_io);
}

const lcd_panel_desc_t lcd_panel_ili9881c_7_6in = {
    .name = "ILI9881C 7.6in GX076-30MB-A1",
    .video_id = "ili9881c_7_6in",
    .h_res = ILI9881C_7_6IN_H_RES,
    .v_res = ILI9881C_7_6IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB888,
    // 本模组反转扫描寄存器后实机显示异常，保留原厂扫描设置，由 P4 PPA 完成方向修正。
    .init_rotation = LV_DISPLAY_ROTATION_180,
    .task_stack = 16384,
    .lcd_init = ili9881c_no_touch_init,
    .touch_attach = NULL,
};

const lcd_panel_desc_t lcd_panel_ili9881c_7_6in_gt911 = {
    .name = "ILI9881C 7.6in GX076-30MB-A1 GT911",
    .video_id = "ili9881c_7_6in",
    .h_res = ILI9881C_7_6IN_H_RES,
    .v_res = ILI9881C_7_6IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB888,
    .init_rotation = LV_DISPLAY_ROTATION_180,
    .task_stack = 16384,
    .lcd_init = ili9881c_lcd_init,
    .touch_attach = lcd_touch_gt911_attach,
};
