// -*- coding: utf-8 -*-
// JD9366TC 10.25 寸 720x1920 MIPI-DSI 长条屏（INX A325，3 Power，无触摸），
// 自包含为一份 lcd_panel_desc_t。
//
// 初始化序列取自厂家《JD9366TC_Single_INX10.25(A325)_720x1920_3 power_wi TESN_
// Long V_Gamma2.0_20251107》，原始 102 条由脚本转换自厂家 JD EVB 写法：
//   SSD_SEND(0x00, 命令, 参数)      → 单参数写
//   SSD_SEND(0x01, 命令, 参数...)   → 多参数写
//   DCS_Short_Write_NP(命令)        → 无参数写（0x11 / 0x29 / 结尾的 0x30）
//
// 与本仓库 JD9366(10.1 寸) 同族：都用 0x30 翻页、同一命令通道，两份厂家表开头逐字
// 相同（Page 1 的 0x78 = 49 61 02 00），所以直接复用 components/esp_lcd_jd9366
// 组件——传入外部命令表时不使用组件默认表，只把外部表原样 tx_param 下发，正好适合
// 逐条照搬厂家序列。做法与 FL7707N 复用 esp_lcd_fl7703 一致。
//
// 2 Lane 依据：厂家于 2026-09-08 补充的初始化截图，在 Page 0x08 的 0x5C 之后、
// 0x62 之前依次补写 0x5D=0x0D、0x5F=0x01；截图注明 0x5F 的 0x01=2 Lane、
// 0x02=3 Lane。原始表加这两条后共 104 条，与 P4 主机的 2 Lane 配置配套使用。
//
// 时序（厂家 JDEVB_*）：720x1920，HSA/HBP/HFP=8/28/40 → htotal 796；
// VSA/VBP/VFP=8/20/180 → vtotal 2128；DOTCLK 101.6MHz ≈ 60.0Hz，行时间 7.835µs。
// 当前点屏配置为 80MHz DPI，保留厂家前后肩，80e6/(796×2128) ≈ 47.23Hz。
// 如后续切到 120MHz，现有条件分支会把 HFP 从 40 补到 184，htotal 940，约 60Hz。
// 当前使用 RGB888、2 Lane 1000Mbps 突发模式，与面板回读的 24 位 DPI 格式一致。
//
// 2026-09-08 用户确认关闭面板回读后 LVGL 显示正常；旋转效果尚未单独确认。

#include "jd9366tc_10_25in_lcd.h"

#include <inttypes.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_jd9366.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_commands.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "soc/mipi_dsi_host_reg.h"
#include "soc/soc.h"

#include "lcd_panel.h"

static const char *TAG = "jd9366tc_10_25in";

// 规格书 1.2 为 8-bit color depth / 16.7M colors；2026-09-08 实测 0x0C=0x70，
// DPI 格式字段[6:4]=7，即 RGB888。主机原 RGB565 与其不匹配，默认改为全链路 RGB888。
//    24bpp 在 2 lane 上带宽更高（720x24/2/(796/80MHz) ≈ 868Mbps，仍在 1000Mbps 内），
//    但只能配 80MHz DPI；120MHz 下要 1103Mbps，超规格。
#ifndef JD9366TC_RGB888
#define JD9366TC_RGB888  1
#endif
#if JD9366TC_RGB888
#define LCD_BITS_PER_PIXEL              24
#define LCD_DPI_PIXEL_FORMAT            LCD_COLOR_PIXEL_FORMAT_RGB888
#define LCD_IO_COLOR_FORMAT             LCD_COLOR_FMT_RGB888
#define LCD_LV_COLOR_FORMAT             LV_COLOR_FORMAT_RGB888
#else
#define LCD_BITS_PER_PIXEL              16
#define LCD_DPI_PIXEL_FORMAT            LCD_COLOR_PIXEL_FORMAT_RGB565
#define LCD_IO_COLOR_FORMAT             LCD_COLOR_FMT_RGB565
#define LCD_LV_COLOR_FORMAT             LV_COLOR_FORMAT_RGB565
#endif
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

// ⚠️ 模组规格书 5.2 AC characteristics：UI instantaneous Halfs 最小 1ns，即每 lane
//    最高 1000Mbps。初版配 1200Mbps 超规格（UI=0.833ns），实测只有背光无画面。
//    突发模式下真正需要的是把一行有效像素在一个行周期内发完：
//    720px x 16bpp / 2 lane / (940/120MHz) ≈ 735Mbps，1000Mbps 有 36% 余量。
// 🧪 视频模式：IDF 的 DPI 驱动固定选突发模式；部分 Jadard 面板只认非突发+同步脉冲
//    （本仓库 JD9365TX 就是靠这一项才点亮的）。非突发要求 lane 速率与像素流严格匹配：
//    pclk x bpp / lane = 120 x 16 / 2 = 960Mbps（UI 1.04ns，仍在规格书 1ns 内）。
#ifndef JD9366TC_NON_BURST
#define JD9366TC_NON_BURST  0
#endif
#if JD9366TC_NON_BURST
#define LCD_MIPI_DSI_LANE_RATE_MBPS     960    // 非突发：必须等于像素流速率
#else
#define LCD_MIPI_DSI_LANE_RATE_MBPS     1000   // 突发：规格书上限，勿再调高
#endif
// P4 的 DPI 时钟只能取 240MHz/N：120(N=2) 才够 60Hz，80(N=3) 只有 47Hz。
// 120MHz 是本仓库从未用过的档位，点屏排查时先退到已被 5 块屏验证过的 80MHz。
#ifndef DPI_CLK_FREQ_MHZ
#define DPI_CLK_FREQ_MHZ                80
#endif

// 视频时序：80MHz 使用厂家前后肩原值，120MHz 档补 HFP（见文件头说明）
#define LCD_HSYNC_PULSE_WIDTH           8
#define LCD_HSYNC_BACK_PORCH            28
#if DPI_CLK_FREQ_MHZ >= 120
#define LCD_HSYNC_FRONT_PORCH           184    // 120MHz：补 HFP 保住 7.835µs 行时间，htotal 940
#else
#define LCD_HSYNC_FRONT_PORCH           40     // 80MHz：厂家原值，htotal 796（行时间拉长到 9.95µs）
#endif
#define LCD_VSYNC_PULSE_WIDTH           8
#define LCD_VSYNC_BACK_PORCH            20
#define LCD_VSYNC_FRONT_PORCH           180    // vtotal = 1920+8+20+180 = 2128
#define LCD_H_TOTAL                     (JD9366TC_10_25IN_H_RES + LCD_HSYNC_PULSE_WIDTH + \
                                         LCD_HSYNC_BACK_PORCH + LCD_HSYNC_FRONT_PORCH)
#define LCD_V_TOTAL                     (JD9366TC_10_25IN_V_RES + LCD_VSYNC_PULSE_WIDTH + \
                                         LCD_VSYNC_BACK_PORCH + LCD_VSYNC_FRONT_PORCH)

// 🧪 默认关闭彩条与面板回读，避免视频启动后切换命令模式打断 framebuffer 输出。
//   TEST_PATTERN=1  → DSI host 硬件彩条，绕过 framebuffer 与 LVGL，只验证链路+时序
//   DSI_READBACK=1  → 初始化前后回读面板寄存器，验证命令通道是否真的通
// 🧪 消隐期是否禁止进入 LP：IDF 默认在行/帧消隐期把链路降到 LP，时钟通道随之停摆。
//    部分面板的 PLL 来不及重新锁定，表现就是「命令全通、视频一个像素都收不到」。
//    本仓库 GX610(12寸) 与 JD9365TX(5.08寸) 都是靠这一项才点亮的。
#ifndef JD9366TC_DISABLE_LP
#define JD9366TC_DISABLE_LP  1
#endif
#ifndef JD9366TC_TEST_PATTERN
#define JD9366TC_TEST_PATTERN  0
#endif
#ifndef JD9366TC_ENABLE_DSI_READBACK
#define JD9366TC_ENABLE_DSI_READBACK  0
#endif

static esp_ldo_channel_handle_t s_phy_ldo = NULL;

// ------------------------------------------------------------------
// 厂家初始化序列（原始 102 条 + 厂家补充的 2 条 Lane 配置，共 104 条）
//   0x30 为翻页寄存器；结尾三条无参数写按厂家 DCS_Short_Write_NP 原样发送。
// ------------------------------------------------------------------
static const jd9366_lcd_init_cmd_t jd9366tc_init_cmds[] = {
    {0x30, (uint8_t []){0x01}, 1, 0},
    {0x78, (uint8_t []){0x49, 0x61, 0x02, 0x00}, 4, 0},
    {0x30, (uint8_t []){0x02}, 1, 0},
    {0x31, (uint8_t []){0x22}, 1, 0},
    {0x32, (uint8_t []){0x0C}, 1, 0},
    {0x33, (uint8_t []){0x30}, 1, 0},
    {0x3D, (uint8_t []){0x3C}, 1, 0},
    {0x3F, (uint8_t []){0x61}, 1, 0},
    {0x40, (uint8_t []){0x08}, 1, 0},
    {0x41, (uint8_t []){0x00, 0x00, 0x20, 0x20, 0x1E, 0x1E, 0x20, 0x20, 0x00, 0x00, 0x20, 0x20}, 12, 0},
    {0x42, (uint8_t []){0x82}, 1, 0},
    {0x43, (uint8_t []){0x30}, 1, 0},
    {0x44, (uint8_t []){0x21}, 1, 0},
    {0x49, (uint8_t []){0xC2}, 1, 0},
    {0x4B, (uint8_t []){0x00}, 1, 0},
    {0x5A, (uint8_t []){0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x1C, 0x18}, 11, 0},
    {0x5B, (uint8_t []){0x21, 0x20, 0x12, 0x10, 0x0E, 0x0C, 0x0A, 0x08, 0x00, 0x23, 0x23}, 11, 0},
    {0x5C, (uint8_t []){0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x1D, 0x19}, 11, 0},
    {0x5D, (uint8_t []){0x21, 0x20, 0x13, 0x11, 0x0F, 0x0D, 0x0B, 0x09, 0x01, 0x23, 0x23}, 11, 0},
    {0x5E, (uint8_t []){0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x1D, 0x01}, 11, 0},
    {0x5F, (uint8_t []){0x21, 0x20, 0x09, 0x0B, 0x0D, 0x0F, 0x11, 0x13, 0x19, 0x23, 0x23}, 11, 0},
    {0x60, (uint8_t []){0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23, 0x1C, 0x00}, 11, 0},
    {0x61, (uint8_t []){0x21, 0x20, 0x08, 0x0A, 0x0C, 0x0E, 0x10, 0x12, 0x18, 0x23, 0x23}, 11, 0},
    {0x64, (uint8_t []){0xFF, 0xFF, 0x3F}, 3, 0},
    {0x65, (uint8_t []){0xFF, 0xFF, 0x3F}, 3, 0},
    {0x6F, (uint8_t []){0x00, 0x10, 0x80}, 3, 0},
    {0x70, (uint8_t []){0x00, 0x10, 0x00}, 3, 0},
    {0x71, (uint8_t []){0xFF, 0xFF, 0xBF}, 3, 0},
    {0x72, (uint8_t []){0xFF, 0xFF, 0x3F}, 3, 0},
    {0x4C, (uint8_t []){0x00, 0x00}, 2, 0},
    {0x4E, (uint8_t []){0x05, 0x05}, 2, 0},
    {0x50, (uint8_t []){0x01, 0x01}, 2, 0},
    {0x55, (uint8_t []){0xFF, 0xFF}, 2, 0},
    {0x56, (uint8_t []){0xFA, 0xFA}, 2, 0},
    {0x57, (uint8_t []){0x00, 0x00}, 2, 0},
    {0x58, (uint8_t []){0xFF, 0xFF}, 2, 0},
    {0x66, (uint8_t []){0xFF, 0xFF}, 2, 0},
    {0x67, (uint8_t []){0xFF, 0xFF}, 2, 0},
    {0x4A, (uint8_t []){0xBF}, 1, 0},
    {0x68, (uint8_t []){0x80}, 1, 0},
    {0x30, (uint8_t []){0x05}, 1, 0},
    {0x31, (uint8_t []){0x30}, 1, 0},
    {0x40, (uint8_t []){0x6F, 0x39, 0x39}, 3, 0},
    {0x30, (uint8_t []){0x07}, 1, 0},
    {0x31, (uint8_t []){0x40}, 1, 0},
    {0x44, (uint8_t []){0x0B}, 1, 0},
    {0x30, (uint8_t []){0x08}, 1, 0},
    {0x33, (uint8_t []){0x05}, 1, 0},
    {0x40, (uint8_t []){0x0A}, 1, 0},
    {0x41, (uint8_t []){0x33}, 1, 0},
    {0x42, (uint8_t []){0x14}, 1, 0},
    {0x47, (uint8_t []){0x0A}, 1, 0},
    {0x48, (uint8_t []){0x0C}, 1, 0},
    {0x50, (uint8_t []){0x10}, 1, 0},
    {0x5A, (uint8_t []){0xD0}, 1, 0},
    {0x5B, (uint8_t []){0x80}, 1, 0},
    {0x5C, (uint8_t []){0x72}, 1, 0},
    // 厂家 2 Lane 截图要求在 Page 0x08 此处依次补写；0x5F 的 0x02 表示 3 Lane。
    {0x5D, (uint8_t []){0x0D}, 1, 0},
    {0x5F, (uint8_t []){0x01}, 1, 0},
    {0x62, (uint8_t []){0x00}, 1, 0},
    {0x65, (uint8_t []){0x5F}, 1, 0},
    {0x30, (uint8_t []){0x0A}, 1, 0},
    {0x33, (uint8_t []){0x10}, 1, 0},
    {0x3F, (uint8_t []){0x50}, 1, 0},
    {0x40, (uint8_t []){0x22}, 1, 0},
    {0x42, (uint8_t []){0x31}, 1, 0},
    {0x43, (uint8_t []){0x00}, 1, 0},
    {0x49, (uint8_t []){0x03}, 1, 0},
    {0x30, (uint8_t []){0x0B}, 1, 0},
    {0x33, (uint8_t []){0x00, 0x38}, 2, 0},
    {0x3C, (uint8_t []){0x00, 0x68}, 2, 0},
    {0x43, (uint8_t []){0xA9}, 1, 0},
    {0x44, (uint8_t []){0x29}, 1, 0},
    {0x3E, (uint8_t []){0x00, 0x04, 0x0B, 0x10, 0x16}, 5, 0},
    {0x3F, (uint8_t []){0x1F, 0x33, 0x37, 0x3C, 0x37, 0x51, 0x58, 0x5F, 0x70, 0x71, 0x7A, 0x85, 0x9A, 0x9B}, 14, 0},
    {0x40, (uint8_t []){0x4D, 0x56, 0x62, 0x73, 0x06, 0x04, 0x0B, 0x10, 0x16}, 9, 0},
    {0x41, (uint8_t []){0x1F, 0x33, 0x37, 0x3C, 0x37, 0x51, 0x58, 0x5F, 0x70, 0x71, 0x7A, 0x85, 0x9A, 0x9B}, 14, 0},
    {0x42, (uint8_t []){0x4D, 0x56, 0x62, 0x73}, 4, 0},
    {0x45, (uint8_t []){0x43}, 1, 0},
    {0x46, (uint8_t []){0x58}, 1, 0},
    {0x48, (uint8_t []){0x28}, 1, 0},
    {0x49, (uint8_t []){0x28}, 1, 0},
    {0x4A, (uint8_t []){0x1B}, 1, 0},
    {0x4E, (uint8_t []){0x0A}, 1, 0},
    {0x4F, (uint8_t []){0x96}, 1, 0},
    {0x50, (uint8_t []){0x50}, 1, 0},
    {0x5A, (uint8_t []){0x05}, 1, 0},
    {0x5B, (uint8_t []){0x43}, 1, 0},
    {0x60, (uint8_t []){0x07}, 1, 0},
    {0x61, (uint8_t []){0x28}, 1, 0},
    {0x67, (uint8_t []){0x13}, 1, 0},
    {0x68, (uint8_t []){0x33}, 1, 0},
    {0x30, (uint8_t []){0x0C}, 1, 0},
    {0x4A, (uint8_t []){0xAB}, 1, 0},
    {0x4B, (uint8_t []){0xD3}, 1, 0},
    {0x62, (uint8_t []){0x41}, 1, 0},
    {0x6F, (uint8_t []){0x26}, 1, 0},
    {0x30, (uint8_t []){0x0D}, 1, 0},
    {0x4C, (uint8_t []){0x74}, 1, 0},
    {0x30, (uint8_t []){0x00}, 1, 0},
    {0x11, NULL, 0, 120},   // 厂家 DCS_Short_Write_NP，无参数
    {0x29, NULL, 0, 10},   // 厂家 DCS_Short_Write_NP，无参数
    {0x35, (uint8_t []){0x00}, 1, 0},
    {0x30, NULL, 0, 0},   // 厂家 DCS_Short_Write_NP，无参数
};

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t jd9366tc_10_25in_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                           const lcd_touch_pins_t *touch_pins,
                                           esp_lcd_panel_handle_t *out_panel,
                                           esp_lcd_panel_handle_t *out_ctrl,
                                           esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;   // 本屏无触摸
    ESP_RETURN_ON_FALSE(out_panel, ESP_ERR_INVALID_ARG, TAG, "out_panel 为空");

    // 0. 背光先关，等面板初始化完再开，避免上电花屏
    const gpio_config_t bl_config = {
        .pin_bit_mask = 1ULL << pin_bl,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&bl_config), TAG, "配置背光脚失败");
    gpio_set_level(pin_bl, 0);

    // 1. 启用 DSI PHY 电源（内部 LDO）
    const esp_ldo_channel_config_t ldo_config = {
        .chan_id = MIPI_DSI_PHY_PWR_LDO_CHAN,
        .voltage_mv = MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_config, &s_phy_ldo), TAG,
                        "申请 DSI PHY LDO 失败");
    ESP_LOGI(TAG, "⚡ MIPI DSI PHY 电源已启用（LDO ch%d, %dmV）",
             MIPI_DSI_PHY_PWR_LDO_CHAN, MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV);

    // 2. DSI 主机为 2 Lane，与本屏 Page 0x08 的厂家 Lane 配置一致
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = JD9366_PANEL_BUS_DSI_2CH_CONFIG();
    bus_config.lane_bit_rate_mbps = LCD_MIPI_DSI_LANE_RATE_MBPS;
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus), TAG, "新建 DSI 总线失败");
    ESP_LOGI(TAG, "📡 DSI 已配置为 %d Lane @ %dMbps（disable_lp=%d 非突发=%d）",
             bus_config.num_data_lanes, LCD_MIPI_DSI_LANE_RATE_MBPS,
             JD9366TC_DISABLE_LP, JD9366TC_NON_BURST);

    // 3. DBI 命令接口（下发厂家序列用）
    esp_lcd_panel_io_handle_t io = NULL;
    const esp_lcd_dbi_io_config_t dbi_config = JD9366_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG, "新建 DBI IO 失败");

    // 4. DPI 视频时序（当前 80MHz 使用厂家前后肩，120MHz 档补 HFP，见文件头）
    const esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = DPI_CLK_FREQ_MHZ,
        .pixel_format = LCD_DPI_PIXEL_FORMAT,
        // P4 v1.x 的 DSI bridge 不做 RGB565/RGB888 转换，输入输出必须使用同一格式。
        .in_color_format = LCD_IO_COLOR_FORMAT,
        .out_color_format = LCD_IO_COLOR_FORMAT,
        .num_fbs = 2,
        .video_timing = {
            .h_size = JD9366TC_10_25IN_H_RES,
            .v_size = JD9366TC_10_25IN_V_RES,
            .hsync_pulse_width = LCD_HSYNC_PULSE_WIDTH,
            .hsync_back_porch  = LCD_HSYNC_BACK_PORCH,
            .hsync_front_porch = LCD_HSYNC_FRONT_PORCH,
            .vsync_pulse_width = LCD_VSYNC_PULSE_WIDTH,
            .vsync_back_porch  = LCD_VSYNC_BACK_PORCH,
            .vsync_front_porch = LCD_VSYNC_FRONT_PORCH,
        },
        .flags.use_dma2d = true,
#if JD9366TC_DISABLE_LP
        .flags.disable_lp = true,   // 消隐期保持连续 HS，不降 LP
#endif
    };

    // 5. 创建面板（复用 JD9366 驱动，喂本屏自己的命令表）
    const jd9366_vendor_config_t vendor_config = {
        .init_cmds = jd9366tc_init_cmds,
        .init_cmds_size = sizeof(jd9366tc_init_cmds) / sizeof(jd9366tc_init_cmds[0]),
        .mipi_config = {
            .dsi_bus = dsi_bus,
            .dpi_config = &dpi_config,
        },
    };
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = pin_rst,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = LCD_BITS_PER_PIXEL,
        .vendor_config = (void *)&vendor_config,
        .flags = { .reset_active_high = 0 },
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_jd9366(io, &panel_config, &panel), TAG,
                        "新建 JD9366TC 面板失败");

#if JD9366TC_NON_BURST
    // 组件内部已建好 DPI 面板但尚未启动视频流，此刻改视频模式寄存器：0 = 非突发同步脉冲。
    // 依赖 ESP32-P4 私有寄存器定义，升级 ESP-IDF 后必须复核字段与调用时序（同 JD9365TX）。
    REG_SET_FIELD(DSI_HOST_VID_MODE_CFG_REG, DSI_HOST_VID_MODE_TYPE, 0);
    ESP_LOGW(TAG, "🧪 已切到非突发同步脉冲视频模式（JD9366TC_NON_BURST=1）");
#endif
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "面板复位失败");

#if JD9366TC_ENABLE_DSI_READBACK
    // ID 回读成功只验证命令通道，不能据此确认 HS 视频或面板模拟电源正常。
    {
        uint8_t id[3] = {0};
        esp_err_t rd = esp_lcd_panel_io_rx_param(io, 0x04, id, sizeof(id));   // RDDID
        if (rd == ESP_OK) {
            ESP_LOGW(TAG, "🔍 面板 ID(0x04) = %02X %02X %02X", id[0], id[1], id[2]);
        } else {
            ESP_LOGW(TAG, "🔍 面板 ID 读取失败：%s（DSI LP 链路可能不通）", esp_err_to_name(rd));
        }
    }
#endif

    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");

#if JD9366TC_ENABLE_DSI_READBACK
    // 初始化后读电源/显示状态，确认厂家序列是否真的被面板执行
    {
        // ESP-IDF v5.5.4 的 mipi_dsi_hal_host_gen_read_short_packet() 会切到命令模式，
        // 返回时不恢复。必须在整个回读组结束后还原，否则 DPI/硬件彩条均停止输出。
        // 依赖 P4 的 MODE_CFG 私有寄存器；升级 IDF 后复核 HAL 行为与该字段。
        const uint32_t saved_mode = REG_GET_FIELD(DSI_HOST_MODE_CFG_REG, DSI_HOST_CMD_VIDEO_MODE);
        uint8_t pm = 0, dm = 0;
        if (esp_lcd_panel_io_rx_param(io, 0x0A, &pm, 1) == ESP_OK) {   // RDDPM
            ESP_LOGW(TAG, "🔍 电源模式(0x0A) = 0x%02X（bit4=睡眠退出 bit2=显示开）", pm);
        } else {
            ESP_LOGW(TAG, "🔍 电源模式(0x0A) 读取失败（视频流已启动时回读本就不保证）");
        }
        if (esp_lcd_panel_io_rx_param(io, 0x0D, &dm, 1) == ESP_OK) {   // RDDIM
            ESP_LOGW(TAG, "🔍 显示模式(0x0D) = 0x%02X", dm);
        }
        uint8_t pixel_format = 0;
        esp_err_t rd = esp_lcd_panel_io_rx_param(io, LCD_CMD_RDD_COLMOD, &pixel_format, 1);
        if (rd == ESP_OK) {
            const uint8_t dpi_format = (pixel_format >> 4) & 0x07;
            ESP_LOGI(TAG, "🔍 面板像素格式(0x0C)=0x%02X，DPI字段=%u，主机为 %s",
                     pixel_format, dpi_format, JD9366TC_RGB888 ? "RGB888" : "RGB565");
            if (dpi_format != (JD9366TC_RGB888 ? 7 : 5)) {
                ESP_LOGW(TAG, "⚠️ 面板 DPI 像素格式与主机配置不一致，请复核 0x0C 回读与厂家说明");
            }
        } else {
            ESP_LOGW(TAG, "⚠️ 面板像素格式回读失败：%s", esp_err_to_name(rd));
        }

        // 按厂家页选择方式核对两条 Lane 写入；无论回读结果如何，都恢复 Page 0。
        const uint8_t page8 = 0x08, page0 = 0x00;
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0x30, &page8, 1), TAG,
                            "切换 Lane 诊断寄存器页失败");
        uint8_t lane_control = 0, lane_count = 0;
        esp_err_t control_ret = esp_lcd_panel_io_rx_param(io, 0x5D, &lane_control, 1);
        esp_err_t count_ret = esp_lcd_panel_io_rx_param(io, 0x5F, &lane_count, 1);
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0x30, &page0, 1), TAG,
                            "恢复面板 Page 0 失败");
        ESP_LOGI(TAG, "🔍 Page08 回读：0x5D=0x%02X(%s)，0x5F=0x%02X(%s)，厂家期望 0x0D/0x01",
                 lane_control, esp_err_to_name(control_ret), lane_count, esp_err_to_name(count_ret));
        const uint32_t readback_mode = REG_GET_FIELD(DSI_HOST_MODE_CFG_REG, DSI_HOST_CMD_VIDEO_MODE);
        REG_SET_FIELD(DSI_HOST_MODE_CFG_REG, DSI_HOST_CMD_VIDEO_MODE, saved_mode);
        ESP_LOGI(TAG, "🔧 DSI 回读模式恢复：读取前=%" PRIu32 "，读取后=%" PRIu32
                 "，恢复后=%" PRIu32 "（0=视频，1=命令）", saved_mode, readback_mode,
                 REG_GET_FIELD(DSI_HOST_MODE_CFG_REG, DSI_HOST_CMD_VIDEO_MODE));
    }
#else
    ESP_LOGI(TAG, "🔧 已关闭面板回读，保持 framebuffer 视频流连续运行");
#endif

#if JD9366TC_TEST_PATTERN
    ESP_ERROR_CHECK(esp_lcd_dpi_panel_set_pattern(panel, MIPI_DSI_PATTERN_BAR_VERTICAL));
    ESP_LOGW(TAG, "🧪 已启用 DPI 垂直彩条测试图案（JD9366TC_TEST_PATTERN=1）");
#else
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_set_pattern(panel, MIPI_DSI_PATTERN_NONE), TAG,
                        "切换 framebuffer 显示失败");
    ESP_LOGI(TAG, "🖥️ 已关闭硬件彩条，使用 framebuffer 显示 LVGL（JD9366TC_TEST_PATTERN=0）");
#endif
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "开显示失败");

    // 仅读主机 MMIO，不发送 DSI 读命令；ESP-IDF v5.5.4 / P4 v1.x，升级时复核。
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_LOGI(TAG, "🔍 DSI 主机状态：COLOR=0x%08" PRIx32 " MODE=0x%08" PRIx32
             " PHY=0x%08" PRIx32 " INT0=0x%08" PRIx32 " INT1=0x%08" PRIx32
             " CMD_MODE=%" PRIu32 " LPCLK=0x%08" PRIx32,
             REG_READ(DSI_HOST_DPI_COLOR_CODING_REG), REG_READ(DSI_HOST_VID_MODE_CFG_REG),
             REG_READ(DSI_HOST_PHY_STATUS_REG), REG_READ(DSI_HOST_INT_ST0_REG),
             REG_READ(DSI_HOST_INT_ST1_REG), REG_GET_FIELD(DSI_HOST_MODE_CFG_REG, DSI_HOST_CMD_VIDEO_MODE),
             REG_READ(DSI_HOST_LPCLK_CTRL_REG));

    // 6. 开背光
    gpio_set_level(pin_bl, 1);

    *out_panel = panel;
    if (out_ctrl) {
        *out_ctrl = panel;
    }
    if (out_io) {
        *out_io = io;
    }
    ESP_LOGI(TAG, "✅ JD9366TC(10.25in INX A325) MIPI LCD 初始化完成（%dx%d, %s, DPI %dMHz≈%dHz）",
             JD9366TC_10_25IN_H_RES, JD9366TC_10_25IN_V_RES,
             JD9366TC_RGB888 ? "RGB888" : "RGB565", DPI_CLK_FREQ_MHZ,
             (DPI_CLK_FREQ_MHZ * 1000000) / (LCD_H_TOTAL * LCD_V_TOTAL));
    return ESP_OK;
}

// ------------------------------------------------------------------
// 面板描述
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_jd9366tc_10_25in = {
    .name = "JD9366TC 10.25in",
    .h_res = JD9366TC_10_25IN_H_RES,
    .v_res = JD9366TC_10_25IN_V_RES,
    .color_format = LCD_LV_COLOR_FORMAT,
    // 720x1920 全屏 1.38M 像素，取 1/4 做绘制缓冲（RGB888 约 1MB x2，走 PSRAM）
    .buffer_px = JD9366TC_10_25IN_H_RES * JD9366TC_10_25IN_V_RES / 4,
    .double_buffer = true,
    .buff_dma = false,
    .buff_spiram = true,
    .sw_rotate = true,
    .direct_mode = false,
    .avoid_tearing = false,
    // 开机为竖屏；横屏由 BOOT 键(GPIO35)切换，见 rotate_key.c。
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = jd9366tc_10_25in_lcd_init,
    .touch_attach = NULL,
};
