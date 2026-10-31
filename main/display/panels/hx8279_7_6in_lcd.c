// GX076F-30MB-A1：1200x1200、HX8279、无触摸。
// 参数来源：用户提供的 1200x1200 otp.txt（93 条 DCS Short Write），
// 以及厂家补充的 Page 1 / B7H=03（2 Lane）、Page 0 / B8H=02，2026-10-31。
// 这里只加载易失寄存器，不执行 OTP 编程。
#include "hx8279_7_6in_lcd.h"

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

static const char *TAG = "hx8279_7_6in";
static esp_ldo_channel_handle_t s_phy_ldo;
static mipi_dsi_hal_context_t *s_dsi_hal;

// ESP-IDF 6.1 的 DSI 总线私有前缀，已核对 esp_lcd/dsi/mipi_dsi_priv.h。
// Generic 写目前需经 HAL；升级 IDF 时必须复核前缀布局和 API，写入无面板接收确认。
typedef struct {
    int bus_id;
    mipi_dsi_hal_context_t hal;
} hx8279_dsi_bus_prefix_t;

// 对照包含厂家最新 B8=02 的寄存器传输；标准 0x11/0x29 仍走 DCS。
#ifndef HX8279_GENERIC_PARAM_TEST
#define HX8279_GENERIC_PARAM_TEST 1
#endif
// 截图：H total=1480，V total=1680，149.18MHz≈60Hz。
// HX8279-D 公开资料上限为 1Gbps/Lane，2 Lane 无法按此时序输出 RGB888/60Hz。
// 首版保持前后肩，使用 IDF 6.1 默认 240MHz 源的三分频：80MHz≈32.18Hz。
// 像素流 80MHz*24/2=960Mbps/Lane；主机设 1000Mbps，链路余量仍须实机验证。
#define HX8279_DPI_CLK_MHZ 80
#define HX8279_LANE_MBPS   1000
#define HX8279_HSA 44
#define HX8279_HBP 148
#define HX8279_HFP 88
#define HX8279_VSA 10
#define HX8279_VBP 467
#define HX8279_VFP 3

typedef struct {
    uint8_t cmd;
    uint8_t value;
} hx8279_init_cmd_t;

static const hx8279_init_cmd_t lcd_init_cmds[] = {
    {0xB0, 0x00},
    {0xC2, 0x0B},
    {0xC4, 0x0D},
    {0xC3, 0x03},
    {0xC5, 0x01},
    {0xBD, 0x4E},
    {0xB0, 0x02},
    {0xC0, 0x00},
    {0xC1, 0x10},
    {0xC2, 0x19},
    {0xC3, 0x26},
    {0xC4, 0x20},
    {0xC5, 0x1F},
    {0xC6, 0x19},
    {0xC7, 0x17},
    {0xC8, 0x10},
    {0xC9, 0x1A},
    {0xCA, 0x18},
    {0xCB, 0x18},
    {0xCC, 0x19},
    {0xCD, 0x1D},
    {0xCE, 0x1E},
    {0xCF, 0x20},
    {0xD0, 0x07},
    {0xD1, 0x00},
    {0xD2, 0x00},
    {0xD3, 0x10},
    {0xD4, 0x19},
    {0xD5, 0x26},
    {0xD6, 0x20},
    {0xD7, 0x1F},
    {0xD8, 0x19},
    {0xD9, 0x17},
    {0xDA, 0x18},
    {0xDB, 0x1A},
    {0xDC, 0x18},
    {0xDD, 0x18},
    {0xDE, 0x19},
    {0xDF, 0x1D},
    {0xE0, 0x1E},
    {0xE1, 0x20},
    {0xE2, 0x07},
    {0xB0, 0x01},
    {0xD3, 0x01},
    {0xE7, 0x02},
    {0xD2, 0x05},
    {0xE6, 0x06},
    {0xD1, 0x07},
    {0xE5, 0x08},
    {0xD0, 0x09},
    {0xE4, 0x0A},
    {0xCF, 0x0B},
    {0xE3, 0x0C},
    {0xCE, 0x1B},
    {0xE2, 0x1C},
    {0xCD, 0x1D},
    {0xE1, 0x1E},
    {0xCA, 0x11},
    {0xC9, 0x12},
    {0xDE, 0x11},
    {0xDD, 0x12},
    {0xC8, 0x0D},
    {0xDC, 0x0E},
    {0xC3, 0x0F},
    {0xD7, 0x10},
    {0xC6, 0x00},
    {0xC7, 0x00},
    {0xC4, 0x00},
    {0xC5, 0x00},
    {0xD8, 0x00},
    {0xD9, 0x00},
    {0xDA, 0x00},
    {0xDB, 0x00},
    {0xB0, 0x03},
    {0xBE, 0x03},
    {0xCC, 0x44},
    {0xC8, 0x07},
    {0xC9, 0x05},
    {0xCA, 0x42},
    {0xE4, 0xF0},
    {0xE5, 0x0A},
    {0xDB, 0x01},
    {0xD9, 0x01},
    {0xD4, 0x01},
    {0xD5, 0x00},
    {0xD6, 0x03},
    {0xD7, 0x04},
    {0xD2, 0x04},
    {0xD3, 0x04},
    {0xCF, 0x60},
    {0xCD, 0x3E},
    {0xB0, 0x00},
    {0xB2, 0x70},
};
_Static_assert(sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]) == 93, "HX8279 参数条数必须为 93");

static esp_err_t hx8279_write(esp_lcd_panel_io_handle_t io, uint8_t cmd, uint8_t value)
{
#if HX8279_GENERIC_PARAM_TEST
    (void)io;
    ESP_RETURN_ON_FALSE(s_dsi_hal, ESP_ERR_INVALID_STATE, TAG, "HX8279 Generic 接口未就绪");
    mipi_dsi_hal_host_gen_write_short_packet(s_dsi_hal, 0, MIPI_DSI_DT_GENERIC_SHORT_WRITE_2,
                                            ((uint16_t)value << 8) | cmd);
#else
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, cmd, &value, 1), TAG,
                        "HX8279 命令 0x%02X=0x%02X 发送失败", cmd, value);
#endif
    return ESP_OK;
}

static esp_err_t hx8279_send_init(esp_lcd_panel_io_handle_t io)
{
    for (size_t i = 0; i < sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]); ++i) {
        ESP_RETURN_ON_ERROR(hx8279_write(io, lcd_init_cmds[i].cmd, lcd_init_cmds[i].value),
                            TAG, "加载 HX8279 原始参数失败，序号=%u", (unsigned)i);
    }
    // 按用户转述的厂家值，分别在对应 Page 下发送。
    ESP_RETURN_ON_ERROR(hx8279_write(io, 0xB0, 0x01), TAG, "切换 HX8279 Page 1 失败");
    ESP_RETURN_ON_ERROR(hx8279_write(io, 0xB7, 0x03), TAG, "设置 HX8279 2 Lane 失败");
    ESP_RETURN_ON_ERROR(hx8279_write(io, 0xB0, 0x00), TAG, "恢复 HX8279 Page 0 失败");
    ESP_RETURN_ON_ERROR(hx8279_write(io, 0xB8, 0x02), TAG, "设置 HX8279 Page 0 B8=02 失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_SLPOUT, NULL, 0),
                        TAG, "HX8279 退出睡眠失败");
    vTaskDelay(pdMS_TO_TICKS(130));
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_DISPON, NULL, 0),
                        TAG, "HX8279 开启显示失败");
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_LOGI(TAG, "HX8279 已发送 93 条原始参数、Page1 B7=03 和 Page0 B8=02（寄存器=%s，开屏=DCS）",
             HX8279_GENERIC_PARAM_TEST ? "Generic 0x23" : "DCS 0x15");
    return ESP_OK;
}

static esp_err_t hx8279_lcd_init(gpio_num_t rst, gpio_num_t bl,
                                const lcd_touch_pins_t *touch_pins,
                                esp_lcd_panel_handle_t *out_panel,
                                esp_lcd_panel_handle_t *out_ctrl,
                                esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;
    ESP_RETURN_ON_FALSE(out_panel, ESP_ERR_INVALID_ARG, TAG, "面板输出参数为空");
    ESP_RETURN_ON_FALSE(!s_phy_ldo, ESP_ERR_INVALID_STATE, TAG, "HX8279 已初始化");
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
    ESP_RETURN_ON_ERROR(gpio_config(&gpio_cfg), TAG, "配置 HX8279 复位与背光失败");
    ESP_GOTO_ON_ERROR(gpio_set_level(bl, 0), fail, TAG, "关闭 HX8279 背光失败");
    ESP_GOTO_ON_ERROR(gpio_set_level(rst, 0), fail, TAG, "拉低 HX8279 复位失败");
    const esp_ldo_channel_config_t ldo_cfg = {.chan_id = 3, .voltage_mv = 2500};
    ESP_GOTO_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &s_phy_ldo), fail, TAG,
                      "申请 DSI PHY 电源失败");
    const esp_lcd_dsi_bus_config_t bus_cfg = {
        .bus_id = 0,
        .num_data_lanes = 2,
        // IDF 6.1 用 0 按芯片修订选择 PHY 参考时钟，兼容本仓库 v1.x/v3.x 配置。
        .phy_clk_src = 0,
        .lane_bit_rate_mbps = HX8279_LANE_MBPS,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_dsi_bus(&bus_cfg, &bus), fail, TAG, "创建 HX8279 DSI 总线失败");
    s_dsi_hal = &((hx8279_dsi_bus_prefix_t *)bus)->hal;
    const esp_lcd_dbi_io_config_t io_cfg = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &io_cfg, &io), fail, TAG, "创建 HX8279 DBI IO 失败");
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_GOTO_ON_ERROR(gpio_set_level(rst, 1), fail, TAG, "释放 HX8279 复位失败");
    vTaskDelay(pdMS_TO_TICKS(120));
    ESP_GOTO_ON_ERROR(hx8279_send_init(io), fail, TAG, "HX8279 初始化命令失败");
    const esp_lcd_dpi_panel_config_t dpi_cfg = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = HX8279_DPI_CLK_MHZ,
        .in_color_format = LCD_COLOR_FMT_RGB888,
        .out_color_format = LCD_COLOR_FMT_RGB888,
        .num_fbs = 2,
        .video_timing = {
            .h_size = HX8279_7_6IN_H_RES,
            .v_size = HX8279_7_6IN_V_RES,
            .hsync_pulse_width = HX8279_HSA,
            .hsync_back_porch = HX8279_HBP,
            .hsync_front_porch = HX8279_HFP,
            .vsync_pulse_width = HX8279_VSA,
            .vsync_back_porch = HX8279_VBP,
            .vsync_front_porch = HX8279_VFP,
        },
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_dpi(bus, &dpi_cfg, &panel), fail, TAG, "创建 HX8279 DPI 面板失败");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(panel), fail, TAG, "启动 HX8279 视频流失败");
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_GOTO_ON_ERROR(gpio_set_level(bl, 1), fail, TAG, "开启 HX8279 背光失败");
    *out_panel = panel;
    // DPI 句柄用于帧缓冲接口；供应商控制命令经 out_io 发送。
    if (out_ctrl) *out_ctrl = panel;
    if (out_io) *out_io = io;
    ESP_LOGI(TAG, "GX076F-30MB-A1 就绪：1200x1200 RGB888，2 Lane/%dMbps，DPI=%dMHz≈%.2fHz，无触摸",
             HX8279_LANE_MBPS, HX8279_DPI_CLK_MHZ,
             HX8279_DPI_CLK_MHZ * 1000000.0 /
                 ((HX8279_7_6IN_H_RES + HX8279_HSA + HX8279_HBP + HX8279_HFP) *
                  (HX8279_7_6IN_V_RES + HX8279_VSA + HX8279_VBP + HX8279_VFP)));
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

const lcd_panel_desc_t lcd_panel_hx8279_7_6in = {
    .name = "HX8279 7.6in GX076F-30MB-A1",
    .video_id = "hx8279_7_6in",
    .h_res = HX8279_7_6IN_H_RES,
    .v_res = HX8279_7_6IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB888,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = hx8279_lcd_init,
    .touch_attach = NULL,
};
