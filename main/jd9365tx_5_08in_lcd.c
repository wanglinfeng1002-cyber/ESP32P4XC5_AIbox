// -*- coding: utf-8 -*-
// JD9365TX 5.08 寸 720x720 MIPI-DSI（IVO G050PH 模组，无触摸），自包含为一份 lcd_panel_desc_t。
//
// 初始化序列来自厂家《9084----code   2lane.txt》，脚本逐条转换生成（54 条）。与原
// 4 Lane 代码机械比对后确认，面板序列仅有 Page 0 / 0xCC 一项不同：4 Lane 为
// 0x33，2 Lane 为 0x31；其余 53 条命令及参数完全一致。厂家原文是 SSD2828 写法：
//   - SSD_SEND(0x11, cmd, p...) 的 0x11 表示 Generic Long Write，第二个参数开始
//     才是发送给面板的完整载荷；
//   - Generic_Short_Write_NP(x) 表示用 Generic Short Write 发送一个命令字；
//     紧随的 Delay(n) 归入该条 delay_ms；
//   - Set_POWER/Set_BOOST/Set_RESET/SSD_LANE/SSD_MODE 是桥接芯片与外围电源的控制，
//     P4 直连 DSI 不需要，已剔除（复位由本文件的 GPIO 时序代替）。
//
// ⚠️ 与本仓库 5 寸那块 JD9365DA 不是同一套命令集：这颗 TX 用 0xDF(90 84 14) 解锁、
//    0xDE 翻页，而 DA 用 0xE1/0xE2/0xE3 密码 + 0xE0 翻页。因此不能直接套用
//    esp_lcd_jd9365 组件。本文件直接创建 DPI 面板，并通过 DBI 口下发厂家序列。
//
// 厂家配套 .dsw 给出的有效区与视频时序：
//   - 720x720，HSA/HBP/HFP=20/40/20，VSA/VBP/VFP=2/19/120；
//   - 原测试板像素时钟为 42MHz，刷新率约 61.0Hz。
// 厂家 C 文件最后的 SSD_MODE(0,1) 要求非突发模式 + 同步脉冲，进入 HS 视频模式。
//
// ⚠️ SSD_LANE(2,0) 只配置 SSD2828 测试主机；JD9365TX 面板侧的 2 Lane 参数由厂家
//    序列中的 Page 0 / 0xCC=0x31 指定，禁止再叠加未经该 TX 版代码确认的寄存器。
//
// ESP32-P4 当前 IDF 默认 DPI 时钟源为 240MHz，只支持整数分频；42MHz 实际会被取整
// 为 40MHz。此处直接配置 40MHz，避免 IDF 的时序补偿改变厂家 porch；实际刷新率
// 约为 58.1Hz（40MHz / 800 / 861）。

#include "jd9365tx_5_08in_lcd.h"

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
#include "soc/mipi_dsi_host_reg.h"
#include "soc/soc.h"

#include "lcd_panel.h"

static const char *TAG = "jd9365tx_5_08in";

// ============ MIPI DSI / DPI 参数 ============
#define LCD_MIPI_DSI_LANE_NUM           2      // P4 硬件上限
#define LCD_MIPI_DSI_LANE_RATE_MBPS     750
#define DPI_CLK_FREQ_MHZ                40     // 240/6 整除，取整分频无偏差
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

// 🧪 DPI 彩条测试图案：由 DSI **host** 图案发生器生成，且会先关掉 bridge 的帧缓冲
//    输出。看到彩条 = host+PHY+面板+视频时序都 OK、面板也接受 2 Lane，问题只在帧
//    缓冲侧；正常运行保持为 0，让 DPI 输出 LVGL 帧缓冲。
#ifndef JD9365TX_TEST_PATTERN
#define JD9365TX_TEST_PATTERN  0
#endif

// DSI 读回需要面板支持 BTA 返回链路；部分模组不支持时底层轮询可能长期阻塞。
// 仅在实验室确认返回链路可用后开启，量产默认关闭。
#ifndef JD9365TX_ENABLE_DSI_READBACK
#define JD9365TX_ENABLE_DSI_READBACK  0
#endif

static esp_ldo_channel_handle_t s_phy_ldo = NULL;

// ESP-IDF v5.5.4 没有公开 Generic Long Write 的 esp_lcd API，只在 HAL 层提供发送函数；
// 同时 esp_lcd_dsi_bus_handle_t 是不透明句柄。这里按 v5.5.4 的私有对象前缀取出 HAL，
// 升级 IDF 时必须重新核对 components/esp_lcd/dsi/mipi_dsi_priv.h 的布局。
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

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t jd9365tx_5_08in_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                          const lcd_touch_pins_t *touch_pins,
                                          esp_lcd_panel_handle_t *out_panel,
                                          esp_lcd_panel_handle_t *out_ctrl,
                                          esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;   // 本批次模组无触摸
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

    // 2. DSI 总线（2 Lane @ 750Mbps）
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    const esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = LCD_MIPI_DSI_LANE_NUM,
        .phy_clk_src = MIPI_DSI_PHY_CLK_SRC_DEFAULT,
        .lane_bit_rate_mbps = LCD_MIPI_DSI_LANE_RATE_MBPS,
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

    // 4. DPI 视频时序（来自厂家配套 .dsw，42MHz 按 IDF 整数分频约束取 40MHz）
    esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = DPI_CLK_FREQ_MHZ,
        // ESP32-P4 v1.x 的 DSI bridge 输入/输出共用 raw_type，不能把 RGB565
        // framebuffer 转成 RGB888 视频流，否则 framebuffer 会被错按 24 位解释。
        // 本屏已实机验证 LVGL、framebuffer 与 DSI 全链路 RGB565 显示正常；
        // 2 Lane、视频时序和厂家初始化序列保持不变。
        .pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
        // 📝 非 direct 的分块刷新用单缓冲即可。（注：并非硬性要求——本仓库
        //    st7703_4in / axs15260_6_2in 等同为非 direct 模式却用 2，工作正常。）
        .num_fbs = 1,
        .video_timing = {
            .h_size = JD9365TX_5_08IN_H_RES,
            .v_size = JD9365TX_5_08IN_V_RES,
            .hsync_pulse_width = 20,
            .hsync_back_porch = 40,
            .hsync_front_porch = 20,   // htotal = 800
            .vsync_pulse_width = 2,
            .vsync_back_porch = 19,
            .vsync_front_porch = 120,  // vtotal = 861
        },
        .flags.use_dma2d = true,
        .flags.disable_lp = true,  // 对齐厂家 SSD_MODE(0,1) 的连续 HS 视频模式
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_dpi(dsi_bus, &dpi_config, &panel), TAG, "新建 DPI 面板失败");

    // 厂家 SSD_MODE(0,1) 明确要求非突发 + 同步脉冲；IDF v5.5.4 的 DPI 驱动在
    // esp_lcd_new_panel_dpi() 中固定选择突发模式，因此需在启动视频流前修正寄存器。
    // 此处依赖 ESP32-P4 私有寄存器定义，升级 ESP-IDF 后必须复核字段与调用时序。
    REG_SET_FIELD(DSI_HOST_VID_MODE_CFG_REG, DSI_HOST_VID_MODE_TYPE, 0);
    ESP_LOGI(TAG, "📡 DSI 已配置为 2 Lane @ 750Mbps，非突发同步脉冲模式");

    // 5. 硬复位（低 10ms → 高 200ms，厂家时序为 RESET 低 100ms 后拉高再等 200ms）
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
    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_level(pin_rst, 1);
    vTaskDelay(pdMS_TO_TICKS(200));

#if JD9365TX_ENABLE_DSI_READBACK
    // 5.5 读面板 ID：验证 DSI LP 链路双向可通、面板确实在应答。
    //     读得到 93 65 xx 之类 = 命令能进得去，问题在视频侧（lane/时序）；
    //     读失败或全 0/全 FF = 命令没被接受（包类型/电源/复位）。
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
    for (size_t i = 0; i < sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]); i++) {
        if (lcd_init_cmds[i].data_bytes) {
            ESP_RETURN_ON_ERROR(jd9365tx_generic_long_write(dsi_bus, lcd_init_cmds[i].cmd,
                                                            lcd_init_cmds[i].data,
                                                            lcd_init_cmds[i].data_bytes),
                                TAG, "Generic Long Write 命令 0x%02X 失败", lcd_init_cmds[i].cmd);
        } else {
            jd9365tx_generic_short_write_command(dsi_bus, lcd_init_cmds[i].cmd);
        }
        if (lcd_init_cmds[i].delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(lcd_init_cmds[i].delay_ms));
        }
    }
    ESP_LOGI(TAG, "📡 厂家 2 Lane 面板参数已生效（Page 0 / CC=0x31）");
    ESP_LOGI(TAG, "📜 厂家 Generic Write 初始化序列下发完成（%u 条）",
             (unsigned)(sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0])));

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
    ESP_LOGI(TAG, "✅ JD9365TX(5.08in IVO G050PH) MIPI LCD 初始化完成（%dx%d, LVGL/DSI 全链路 RGB565）",
             JD9365TX_5_08IN_H_RES, JD9365TX_5_08IN_V_RES);
    return ESP_OK;
}

// ------------------------------------------------------------------
// 面板描述（720x720，无触摸）
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_jd9365tx_5_08in = {
    .name = "JD9365TX 5.08in",
    .h_res = JD9365TX_5_08IN_H_RES,
    .v_res = JD9365TX_5_08IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB565,
    .buffer_px = JD9365TX_5_08IN_H_RES * 50,
    .double_buffer = false,
    .buff_dma = true,
    .buff_spiram = false,
    .sw_rotate = true,
    .direct_mode = false,
    .avoid_tearing = false,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = jd9365tx_5_08in_lcd_init,
    .touch_attach = NULL,
};
