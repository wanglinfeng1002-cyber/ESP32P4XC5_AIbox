// -*- coding: utf-8 -*-
// JD9365TX 5.08 寸 720x720 MIPI-DSI（IVO G050PH 模组，Jadard In-Cell 触摸），
// 自包含为一份 lcd_panel_desc_t。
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
#include "soc/mipi_dsi_host_reg.h"
#include "soc/soc.h"

#include "lcd_panel.h"

static const char *TAG = "jd9365tx_5_08in";

// ============ MIPI DSI / DPI 参数 ============
#define LCD_MIPI_DSI_LANE_NUM           2      // P4 硬件上限
// ⚠️ 非突发(sync pulses)模式下 lane 速率必须匹配像素流：pclk*bpp/lane =
//    40MHz*16/2 = 320Mbps。此前配 750Mbps 时 host 每行提前发完像素，与面板
//    行相位错开，画面表现为水平回卷约半屏（内容从中间断开、左右互换）。
//    仓库其它屏不受影响是因为它们走 IDF 默认的突发模式，比率无关紧要。
#define LCD_MIPI_DSI_LANE_RATE_MBPS     320
#define DPI_CLK_FREQ_MHZ                40     // 240/6 整除，取整分频无偏差
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

// 🧪 DPI 彩条测试图案：由 DSI **host** 图案发生器生成，且会先关掉 bridge 的帧缓冲
//    输出。看到彩条 = host+PHY+面板+视频时序都 OK、面板也接受 2 Lane，问题只在帧
//    缓冲侧；正常运行保持为 0，让 DPI 输出 LVGL 帧缓冲。
// 🖐️ TP 复位补偿轮数：1=沿用原流程；2=显示序列下发后再复位一次并重下序列，
//    以满足厂家「LCD 先点亮再复位 TP」的要求（本板 TP_RESET 与 LCD_RST 共用）。
#ifndef JD9365TX_TP_RESET_PASSES
#define JD9365TX_TP_RESET_PASSES  2
#endif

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
    (void)touch_pins;   // 触摸与 LCD 共用复位脚，由本函数完成唯一一次硬复位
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
    ESP_LOGI(TAG, "📡 DSI 已配置为 %d Lane @ %dMbps，非突发同步脉冲模式",
             LCD_MIPI_DSI_LANE_NUM, LCD_MIPI_DSI_LANE_RATE_MBPS);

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
    for (int pass = 0; pass < JD9365TX_TP_RESET_PASSES; pass++) {
    if (pass == 1) {
        // 🖐️ 厂家《TP 调试指导》要求的顺序是「LCD 先点亮 → 再给 TP 复位」，
        //    而本板 TP_RESET 与 LCD_RST 共用 IO26，首轮复位时显示还没起来。
        //    这里在首轮显示序列下发完成后补一次复位（此时面板已被完整配置过、
        //    内部 AVDD/AVEE 建立过），复位后重新下发一遍序列恢复画面。
        //    实测若 SRAM(0x2xxxxxxx) 仍读回全 0，说明与复位时序无关。
        ESP_LOGW(TAG, "🖐️ 显示序列已下发，按厂家要求补一次 TP 复位后重下序列");
        gpio_set_level(pin_rst, 1);
        vTaskDelay(pdMS_TO_TICKS(5));
        gpio_set_level(pin_rst, 0);
        vTaskDelay(pdMS_TO_TICKS(20));
        gpio_set_level(pin_rst, 1);
        vTaskDelay(pdMS_TO_TICKS(200));
    }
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
// In-Cell 触摸（JD9365TX 内置，I2C 从机地址 0x68）
// ------------------------------------------------------------------
// 厂家《Jadard TP 调试指导 only for Linux && RTOS》确认：
//   - 从机地址 Device ID[6:0] = 0x68（不含 R/W 位，P-113）
//   - TCH_ATTN  低有效中断，坐标就绪时拉低（面板脚 25 → 本板 IO27）
//   - TCH_IO_SDA/SCL 开漏 I2C（面板脚 26/27 → 本板 IO28/IO29）
//   - TCH_RESET_N 低有效复位（面板脚 28，本板与 LCD_RST 共用 IO26）
//   - CHIP ID 寄存器 0x40008076，JD9365TX 期望值 0x9084
//   - 报点寄存器 0x20011120，首点 X/Y 为 16 位大端坐标
//   - 分辨率寄存器 0x20000904，X/Y 为 16 位小端值
//   - 常用 Backdoor 模式：先发送 F2 AA 55 0F F0 68，再用 F3/F2 读写寄存器
//   - 默认使用下降沿、低有效、Type II 中断，报点读取后自动释放
//
// ⚠️ 铁律（仓库踩过的坑）：绝不在 LVGL 周期回调里盲读触摸 I2C——空闲时读回的
//    是内部指针漫游的确定性乱帧，会被当成幻影触摸导致光标乱飘。这里用
//    LV_INDEV_MODE_EVENT：ISR 只发通知 → 任务读 I2C 更新缓存 → 推送 LVGL。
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

    // 厂家《Jadard TP 通讯(I2C)与报点说明》的常用模式进入指令。
    // 每次寄存器操作前重新发送，兼容软复位导致 Backdoor 状态丢失的情况。
    static const uint8_t command[] = {0xF2, 0xAA, 0x55, 0x0F, 0xF0, 0x68};
    const esp_err_t ret = i2c_master_transmit(s_tp_dev, command, sizeof(command),
                                               TP_I2C_TIMEOUT_MS);
    if (ret == ESP_OK) {
        // 厂家未给出最短间隔；保留 1ms 让固件完成模式切换，避免紧接 F3 时仍在旧模式。
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return ret;
}

// 🖐️ SRAM(0x2xxxxxxx) 专用读法——照抄厂家 RTOS 参考代码 JD9261T_RD_Reg()：
//    发「裸 4 字节寄存器地址」（无 F3 前缀、无长度字段）→ STOP → 延时 50us →
//    新 START 直接读 N 字节。报点/固件版本/分辨率都用它，且**不进后门**
//    （正文"非 backdoor mode：讀寄存器指令 => 0x20011120 可以直接读出报点封包"）。
//    实测 Backdoor F3 + 重复起始只对 0x4 硬件寄存器有效，读 SRAM 恒为全 0。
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
    esp_rom_delay_us(50);   // 厂家 RTOS 代码：STOP 后 delay_us(50) 再 START 读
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
        // 尾字节按地址空间区分：厂家抓包读硬件寄存器 0x40008076 用 0x03，
        // 读 SRAM 里的报点寄存器 0x20011120 用 0x01（F3 20 01 11 20 **01**）。
        // 实测 CHIP_ID(0x4xxxxxxx) 用 0x03 能读到 0x9084，而固件版本/分辨率
        // (0x2xxxxxxx) 用 0x03 读回全 0 —— 故 0x2 空间改用 0x01。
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

    // ⚠️ 必须用「重复起始(Sr)」把写地址与读数据连成一笔事务：厂家逻辑分析仪
    //    抓包为 `Start Wr D0: 40 00 80 76 00 04` → `Repeat Start Rd D1: ...`。
    //    早先写成 transmit(带 STOP) + 延时 + receive(新 START)，芯片按两笔独立
    //    事务处理、第二笔没有地址上下文，读回恒为全 0（实测踩过）。
    //    i2c_master_transmit_receive() 正是发重复起始，不要拆回两次调用。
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
                // 首轮全部返回无效 ID 后，按厂家要求组合执行软复位和 Por Init。
                // 每种协议分别尝试，ACK 只表示总线收到数据，不代表固件接受了命令。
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
            // 厂家抓包为「Wr 40 00 80 76 00 04 → Rd 69 90 00 00」：长度字段填 4、
            // 读回 4 字节，芯片 ID 取前 2 字节小端。按 2 字节读也能 ACK，但与
            // 抓包不一致，这里对齐厂家实测行为。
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

// 厂家抓包给出的 JD9365TX 首点格式：
//   data[0] = 当前触点数，data[3..4] = X（大端），data[5..6] = Y（大端）。
// 当前 LVGL 指针设备只消费首点；其余触点仍保留在原始帧中，后续钢琴直触摸功能
// 如需多点，可在拿到厂家完整 B_3PA 字段表后扩展，而不猜测记录步长。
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
    uint8_t buf[TP_REPORT_BYTES];
    while (1) {
        // 正常由下降沿唤醒。100ms 超时只用于低电平兜底，不在 INT 空闲为高时读 I2C。
        const bool by_int = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100)) > 0;
        if (!by_int && gpio_get_level(s_tp_int_pin) != 0) {
            continue;
        }

        memset(buf, 0, sizeof(buf));
        const esp_err_t rd = jd9365tx_touch_reg_read(TP_REPORT_REG, buf, sizeof(buf));
        if (rd != ESP_OK) {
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

    // 先扫全总线：用于判定 0x68 的应答是否真实。若大量地址都"应答"，
    //    说明是总线悬空导致的假应答，而不是真有器件。probe 只发地址不写数据。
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

    // 只认手册给的 0x68。同总线上还挂着 AXP2101(0x34) 等器件，
    //    对未知地址写寄存器会切掉整板供电（曾致 Brownout 开机即关机）。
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

    // LCD/TP 共用 GPIO26，显示初始化完成后不能再次硬复位；使用厂家给出的软复位和
    // Por Init 组合刷新 TP 固件参数，然后再读取版本、分辨率与报点。
    ret = jd9365tx_touch_reg_write_u8(TP_SOFT_RESET_REG, 0xA5);
    if (ret == ESP_OK) {
        ret = jd9365tx_touch_reg_write_u8(TP_POR_INIT_REG, 0x00);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "❌ 刷新 JD9365TX 触摸固件参数失败：%s", esp_err_to_name(ret));
        goto err_release_i2c;
    }
    // 厂家《TP 调试指导》要求复位后等 100~200ms 固件才开始上报，20ms 不够。
    vTaskDelay(pdMS_TO_TICKS(200));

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
    .touch_attach = jd9365tx_touch_attach,
};
