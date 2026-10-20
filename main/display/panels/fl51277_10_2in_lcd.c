// -*- coding: utf-8 -*-
// FL51277 10.2 寸 440x1920 MIPI-DSI 长条屏（高信 GX1011S20217-TDDI，IVO G102CH IPS，
// 正扫，TDDI 内置触摸），自包含为一份 lcd_panel_desc_t。
//
// 初始化序列取自厂家《FL51277_IVO10.2_G102CH_IPS_Code_PIC_正掃_60Hz_V1.0_20260730-gamma2.2》，
// 26 条由脚本从厂家 DSI_CMD(长度, 命令)/DSI_PA(参数) 写法转换（长度字段 = 命令 + 参数，
// 26 条全部与实际参数个数一致），未手抄。FL51277 与本仓库 FL7707N/FL7703 一样逐条走
// DCS 写，所以复用 components/esp_lcd_fl7703 组件：传入外部命令表时组件只按表下发，
// 不夹带其他命令。
//
// 相对厂家原文的改动：
//   1. 0xA4 的 0x33(4 Lane) 改为 0x31(2 Lane)。厂家原文注释 "33 4LANE 31 2LANE"；
//      规格书标称 4 Lane，但 ESP32-P4 只有 2 Lane。
//   2. 0x11 退出睡眠后重新解锁并补写 0xA4=0x31（同族 FL7707-G5 的实测经验）。
//   3. 0x11 起的退出睡眠序列移到 DPI 视频流启动之后再发（FL51277 无内部 RAM）；0x29 只由
//      disp_on_off() 发一次，TE 未接线故不发 0x35；开显示后等约 3 帧再开背光。
//
// 时序（规格书 Table 5 / 厂家 .txt）：440x1920，HSA/HBP/HFP=20/40/40 → htotal 540；
// VSA/VBP/VFP=4/12/273 → vtotal 2209（规格书写 2009 是笔误，按各项相加并与 71MHz
// DCLK、60Hz 吻合的是 2209）。时序与像素时钟必须与厂家完全一致，2026-10-19 实测：
//   - 240MHz 整数分频取 80MHz、HFP 补到 104（htotal 604）保行时间：FFFFFF~F0F0F0 高灰阶
//     出现固定黑色竖线，E0E0E0 以下正常，帧缓冲逐行逐列核对无误，调 Vop/VCOM 无效；
//   - 80MHz、htotal 540、VFP 补到 533 保 60Hz：竖线消失，但行时间 6.75µs 短于厂家 7.55µs，
//     边缘 2px 色带实测面板只显示 1918 行（最后 2 行不亮，移 VBP 只是平移、开 0xD7
//     自动前后肩无效）。
// 因此 DPI 时钟改用 APLL 直接输出 71.57MHz（一分频），时序全部用厂家原值，
// 71.57e6/(540x2209) ≈ 60.0Hz，1920 行全部显示、无竖线。
//
// 像素格式：数据手册 MIPI 数据类型表只列了 0x3E（Packed Pixel Stream 24-bit RGB888），
// 没有 16 位格式，所以全链路使用 RGB888。2 Lane 带宽 71.57MHz x 24bpp / 2 ≈ 859Mbps，
// 取 1000Mbps；数据手册 AC 特性 UI 半周期最小 0.8ns，即每 Lane 最高 1250Mbps。
//
// 触摸：FL51277 为 TDDI（Forcelead 属 Sitronix），触摸走面板另一个 6Pin 座子的 I2C，协议按厂家
// 《ST_TDDI_TPDriver_v45.00.250704_01》Linux 驱动移植（I2C + TP_WITH_FLASH 配置，固件在 IC
// 内置 Flash，主机无需下载）：7 位地址 0x55，16 位大端寄存器地址；读操作先写地址并 STOP，
// 隔 50µs 再单独读（厂家 NonStretch 固件要求，不用 repeated start）。INT 下降沿触发，
// 从 0x10 读 max_touches×7+5 字节，buf[4] 起每点 7 字节，末字节为可选校验和。
// TP_RESX 与 LCD 共用 IO26，LCD 初始化时已复位；之后触摸侧不再翻转复位脚，以免把显示一起复位。

#include "fl51277_10_2in_lcd.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_clk_tree.h"
#include "esp_private/esp_clk_tree_common.h"
#include "esp_lcd_fl7703.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "lcd_panel.h"
#include "touch_recovery.h"

static const char *TAG = "fl51277_lcd";

// ============ MIPI DSI PHY 供电（内部 LDO，与其他屏一致）============
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

#define LCD_BIT_PER_PIXEL               24
#define FL51277_DPI_CLK_MHZ             72          // APLL 71.57MHz 一分频（取整只用于选分频系数）
#define FL51277_APLL_HZ                 71570000    // 厂家 DCLK 71.57MHz
#define FL51277_LANE_RATE_MBPS          1000

// 视频时序：全部为厂家原值，勿为凑整数分频改前后肩（见文件头说明）
#define LCD_HSYNC_PULSE_WIDTH           20
#define LCD_HSYNC_BACK_PORCH            40
#define LCD_HSYNC_FRONT_PORCH           40     // htotal 540
#define LCD_VSYNC_PULSE_WIDTH           4
#define LCD_VSYNC_BACK_PORCH            12
#define LCD_VSYNC_FRONT_PORCH           273    // vtotal 2209
#define LCD_H_TOTAL                     (FL51277_10_2IN_H_RES + LCD_HSYNC_PULSE_WIDTH + \
                                         LCD_HSYNC_BACK_PORCH + LCD_HSYNC_FRONT_PORCH)
#define LCD_V_TOTAL                     (FL51277_10_2IN_V_RES + LCD_VSYNC_PULSE_WIDTH + \
                                         LCD_VSYNC_BACK_PORCH + LCD_VSYNC_FRONT_PORCH)

// 🧪 点屏排查开关（默认均关闭）：
//   FL51277_DISABLE_LP=1   → 消隐期保持连续 HS，不降 LP（GX610/JD9365TX/JD9366TC 靠这一项点亮）
//   FL51277_TEST_PATTERN=1 → DSI 主机硬件彩条，绕过 framebuffer 与 LVGL，只验证链路与时序
#ifndef FL51277_DISABLE_LP
#define FL51277_DISABLE_LP    0
#endif
#ifndef FL51277_TEST_PATTERN
#define FL51277_TEST_PATTERN  0
#endif

static esp_ldo_channel_handle_t s_phy_ldo = NULL;

// ------------------------------------------------------------------
// 厂家初始化序列（26 条，逐条对应 .txt 里的 DSI_CMD/DSI_PA；另加退出睡眠后的 4 条补写）
// ------------------------------------------------------------------
static const fl7703_lcd_init_cmd_t fl51277_init_cmds[] = {
    // 打开 CMD2 / CMD3 / CMD4 寄存器页
    {0x99, (uint8_t[]){0x71, 0x02, 0xA2}, 3, 0},
    {0x99, (uint8_t[]){0x71, 0x02, 0xA3}, 3, 0},
    {0x99, (uint8_t[]){0x71, 0x02, 0xA4}, 3, 0},
    // VGH=16V / VGL=-11V
    {0xB0, (uint8_t[]){0x22, 0x6D, 0x1E, 0x6D, 0x2F, 0x39, 0x39}, 7, 0},
    // VGMP/VGMN：Vop=5.0V
    {0xB7, (uint8_t[]){0x64, 0x64}, 2, 0},
    // VCOM=-0.78V
    {0xBF, (uint8_t[]){0x2F, 0x2F}, 2, 0},
    // VBP/VFP 与 RAM 局部显示：有效 440RGB，起始偏移 40RGB（1440 路源极只用 440x3）
    {0xD7, (uint8_t[]){0x10, 0x10, 0x20, 0x3B, 0xC0, 0xC0, 0xD0, 0xB8, 0x00, 0x28}, 10, 0},
    {0xA3, (uint8_t[]){0x40, 0x03, 0x80, 0xFF, 0x45, 0x05, 0x00, 0x00, 0x00, 0x00, 0x46, 0x00, 0x00, 0x12,
                      0x00, 0x45, 0x05, 0x00, 0x00, 0x00, 0x00, 0x46, 0x00, 0x00, 0x12, 0x20, 0x52, 0x00,
                      0x05, 0x00, 0x00, 0xFF}, 32, 0},
    // MIPI Lane：0x31=2 Lane（厂家原值 0x33=4 Lane，P4 只有 2 Lane）
    {0xA4, (uint8_t[]){0x31}, 1, 0},
    // GIP STV 时序
    {0xA6, (uint8_t[]){0x55, 0x00, 0x24, 0x55, 0x35, 0x00, 0x00, 0x03, 0x4F, 0x4F, 0x00, 0x24, 0x55, 0x37,
                      0x00, 0x00, 0x01, 0x4F, 0x4F, 0x00, 0x24, 0x55, 0x35, 0x00, 0x00, 0x03, 0x4F, 0x4F,
                      0x00, 0x24, 0x55, 0x37, 0x00, 0x00, 0x01, 0x4F, 0x4F, 0x00, 0x00, 0x06, 0x00, 0x00,
                      0x00, 0x00}, 44, 0},
    // GIP CK 时序
    {0xA7, (uint8_t[]){0x14, 0x14, 0x00, 0x64, 0x40, 0x07, 0x16, 0x41, 0x02, 0x08, 0x07, 0x4F, 0x59, 0x00,
                      0x64, 0x40, 0x25, 0x34, 0x03, 0x04, 0x06, 0x05, 0x4F, 0x59, 0x00, 0x64, 0x40, 0x07,
                      0x16, 0x01, 0x02, 0x08, 0x07, 0x4F, 0x59, 0x00, 0x64, 0x40, 0x25, 0x34, 0x03, 0x04,
                      0x06, 0x05, 0x4F, 0x59, 0x00, 0x53}, 48, 0},
    // GOUT 映射（正扫）
    {0xAC, (uint8_t[]){0x15, 0x16, 0x14, 0x17, 0x1A, 0x0F, 0x1B, 0x0E, 0x1C, 0x0D, 0x1C, 0x0C, 0x07, 0x06,
                      0x05, 0x04, 0x11, 0x12, 0x10, 0x13, 0x1A, 0x0B, 0x1B, 0x0A, 0x1C, 0x09, 0x1C, 0x08,
                      0x03, 0x02, 0x01, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x00}, 37, 0},
    {0xAD, (uint8_t[]){0xCC, 0x40, 0x06, 0x00, 0x06, 0x5E, 0x2F}, 7, 0},
    {0xE8, (uint8_t[]){0x30, 0x07, 0x00, 0x6B, 0x6B, 0x9C, 0x00, 0xE2, 0x04, 0x00, 0x00, 0x00, 0x00, 0xEF}, 14, 0},
    {0x75, (uint8_t[]){0x03, 0x04}, 2, 0},
    {0xE7, (uint8_t[]){0x8B, 0x3C, 0x00, 0x0C, 0xF0, 0x5D, 0x00, 0x5D, 0x00, 0x5D, 0x00, 0x5D, 0x00, 0xFF,
                      0x00, 0x08, 0x7B, 0x00, 0x00, 0xC8, 0x6A, 0x5A, 0x08, 0x1A, 0x3C, 0x00, 0xC1, 0x01,
                      0x8C, 0x01, 0x7F, 0xF0, 0x22}, 33, 0},
    {0xE9, (uint8_t[]){0x3C, 0x7F, 0x08, 0x08, 0x1A, 0x7A, 0x22, 0x1A, 0x33}, 9, 0},
    {0xA9, (uint8_t[]){0x00, 0x00, 0xF3}, 3, 0},
    // 正极性 Gamma 2.2
    {0xC8, (uint8_t[]){0x00, 0x12, 0x28, 0x39, 0x57, 0x00, 0x87, 0x03, 0xCD, 0x04, 0x11, 0x25, 0x07, 0x8C,
                      0x02, 0x21, 0xD1, 0x02, 0x08, 0x00, 0x22, 0x3C, 0x0D, 0x7A, 0x0B, 0x32, 0xDC, 0x0B,
                      0x2F, 0x0E, 0xF3, 0x72, 0x0E, 0xA4, 0xC1, 0x03, 0xD2}, 37, 0},
    // 负极性 Gamma 2.2
    {0xC9, (uint8_t[]){0x00, 0x12, 0x28, 0x39, 0x57, 0x00, 0x87, 0x03, 0xCD, 0x04, 0x11, 0x25, 0x07, 0x8C,
                      0x02, 0x21, 0xD1, 0x02, 0x08, 0x00, 0x22, 0x3C, 0x0D, 0x7A, 0x0B, 0x32, 0xDC, 0x0B,
                      0x2F, 0x0E, 0xF3, 0x72, 0x0E, 0xA4, 0xC1, 0x03, 0xD2}, 37, 0},
    // 2 Power 模式
    {0xF1, (uint8_t[]){0x0C, 0x0C, 0x17}, 3, 0},
    {0x76, (uint8_t[]){0x04, 0x74, 0x3F}, 3, 0},
};

// FL51277 无内部 RAM，退出睡眠须在 DPI 视频流启动之后发送（面板在此时同步输入时序）；
// 0x29 由 disp_on_off() 发送，TE 未接线故不开 0x35。
static const fl7703_lcd_init_cmd_t fl51277_sleep_out_cmds[] = {
    {0x11, (uint8_t[]){0x00}, 0, 150},   // 退出睡眠，数据手册要求 ≥120ms 后再发其他命令
    // 预防性补写：同族 FL7707-G5 实测退出睡眠后 Lane 寄存器会重新载入 OTP 默认 4 Lane，
    // 导致按 4 Lane 解析视频而全黑；这里重新解锁并补写 2 Lane，再开显示（非厂家原文）。
    {0x99, (uint8_t[]){0x71, 0x02, 0xA2}, 3, 0},
    {0x99, (uint8_t[]){0x71, 0x02, 0xA3}, 3, 0},
    {0x99, (uint8_t[]){0x71, 0x02, 0xA4}, 3, 0},
    {0xA4, (uint8_t[]){0x31}, 1, 0},
    {0x36, (uint8_t[]){0x00}, 1, 0},     // 正扫
};

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t fl51277_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                  const lcd_touch_pins_t *touch_pins,
                                  esp_lcd_panel_handle_t *out_panel,
                                  esp_lcd_panel_handle_t *out_ctrl,
                                  esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;   // 触摸在 touch_attach 里创建（共享复位已在本函数完成）
    ESP_RETURN_ON_FALSE(out_panel, ESP_ERR_INVALID_ARG, TAG, "out_panel 为空");

    // 0. 背光先关，等面板初始化完再开，避免上电花屏
    gpio_config_t bl_cfg = {
        .pin_bit_mask = 1ULL << pin_bl,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&bl_cfg), TAG, "背光脚配置失败");
    gpio_set_level(pin_bl, 0);

    // 1. 启用 DSI PHY 电源（内部 LDO）
    esp_ldo_channel_config_t ldo_cfg = {
        .chan_id = MIPI_DSI_PHY_PWR_LDO_CHAN,
        .voltage_mv = MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &s_phy_ldo), TAG, "申请 DSI PHY LDO 失败");
    ESP_LOGI(TAG, "⚡ MIPI DSI PHY 电源已启用（LDO ch%d, %dmV）",
             MIPI_DSI_PHY_PWR_LDO_CHAN, MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV);

    // 2. DSI 总线：2 Lane，与初始化表 0xA4=0x31 配套
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = FL7703_PANEL_BUS_DSI_2CH_CONFIG();
    bus_config.lane_bit_rate_mbps = FL51277_LANE_RATE_MBPS;
    // 组件宏写死 MIPI_DSI_PHY_CLK_SRC_DEFAULT（=PLL_F20M，仅 P4 <v3.0 可用），P4 v3.x 上
    // 会在 _mipi_dsi_ll_set_phy_pllref_clock_source() 里 abort。填 0 让 IDF 按芯片版本
    // 自选（<v3 用 PLL_F20M，≥v3 用 XTAL）。适配 ESP-IDF v5.5.5，升级时复核该回退逻辑。
    bus_config.phy_clk_src = 0;
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus), TAG, "新建 DSI 总线失败");
    ESP_LOGI(TAG, "📡 DSI 已配置为 %d Lane @ %dMbps（disable_lp=%d）",
             bus_config.num_data_lanes, FL51277_LANE_RATE_MBPS, FL51277_DISABLE_LP);

    // 3. DBI 命令接口（下发厂家序列用）
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_dbi_io_config_t dbi_config = FL7703_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG, "新建 DBI IO 失败");

    // 4a. DPI 时钟改用 APLL 输出厂家 71.57MHz（240MHz 整数分频做不到）。
    //     先上电再设频：APLL 未上电时 esp_clk_tree_src_set_freq_hz() 只暂存系数，而 DPI 驱动
    //     会先读 APLL 当前频率算分频，读到的是旧值。esp_clk_tree_enable_src() 为 IDF 私有接口，
    //     适配 ESP-IDF v6.1，升级时复核。
    ESP_RETURN_ON_ERROR(esp_clk_tree_enable_src(SOC_MOD_CLK_APLL, true), TAG, "APLL 上电失败");
    uint32_t apll_real_hz = 0;
    ESP_RETURN_ON_ERROR(esp_clk_tree_src_set_freq_hz(SOC_MOD_CLK_APLL, FL51277_APLL_HZ, &apll_real_hz), TAG,
                        "APLL 设频失败");
    ESP_LOGI(TAG, "⏱️ APLL 目标 %luHz，实际 %luHz", (unsigned long)FL51277_APLL_HZ, (unsigned long)apll_real_hz);

    // 4. DPI 视频时序（APLL 71.57MHz，厂家原值，见文件头）
    esp_lcd_dpi_panel_config_t dpi_config = {
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_APLL,
        .dpi_clock_freq_mhz = FL51277_DPI_CLK_MHZ,
        .virtual_channel = 0,
        // P4 v1.x 的 DSI bridge 不做 RGB565/RGB888 转换，输入输出必须使用同一格式。
        .in_color_format = LCD_COLOR_FMT_RGB888,
        .out_color_format = LCD_COLOR_FMT_RGB888,
        .num_fbs = 2,
        .video_timing = {
            .h_size = FL51277_10_2IN_H_RES,
            .v_size = FL51277_10_2IN_V_RES,
            .hsync_pulse_width = LCD_HSYNC_PULSE_WIDTH,
            .hsync_back_porch  = LCD_HSYNC_BACK_PORCH,
            .hsync_front_porch = LCD_HSYNC_FRONT_PORCH,
            .vsync_pulse_width = LCD_VSYNC_PULSE_WIDTH,
            .vsync_back_porch  = LCD_VSYNC_BACK_PORCH,
            .vsync_front_porch = LCD_VSYNC_FRONT_PORCH,
        },
#if FL51277_DISABLE_LP
        .flags.disable_lp = true,
#endif
    };

    // 5. 创建面板（复用 FL7703 驱动，喂本屏自己的命令表）
    fl7703_vendor_config_t vendor_config = {
        .init_cmds = fl51277_init_cmds,
        .init_cmds_size = sizeof(fl51277_init_cmds) / sizeof(fl51277_init_cmds[0]),
        .flags = { .use_mipi_interface = 1 },
        .mipi_config = {
            .mipi_dsi_bus = dsi_bus,
            .dpi_config = &dpi_config,
        },
    };
    const esp_lcd_panel_dev_config_t lcd_dev_config = {
        .reset_gpio_num = pin_rst,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = LCD_BIT_PER_PIXEL,
        .vendor_config = (void *)&vendor_config,
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_fl7703(io, &lcd_dev_config, &panel), TAG, "新建 FL51277 面板失败");
    // 复位：低 10ms、释放后等 120ms，满足数据手册 Trst_width≥1ms / Trst_time≥120ms
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "面板复位失败");
    // 下发寄存器配置并启动 DPI 视频流（组件在命令表发完后才开视频）
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");
    // 视频流已在跑，再退出睡眠
    for (size_t i = 0; i < sizeof(fl51277_sleep_out_cmds) / sizeof(fl51277_sleep_out_cmds[0]); i++) {
        const fl7703_lcd_init_cmd_t *c = &fl51277_sleep_out_cmds[i];
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, c->cmd, c->data, c->data_bytes), TAG,
                            "退出睡眠序列 0x%02X 下发失败", c->cmd);
        if (c->delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(c->delay_ms));
        }
    }

#if FL51277_TEST_PATTERN
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_set_pattern(panel, MIPI_DSI_PATTERN_BAR_VERTICAL), TAG,
                        "开启硬件彩条失败");
    ESP_LOGW(TAG, "🧪 已启用 DPI 垂直彩条测试图案（FL51277_TEST_PATTERN=1）");
#endif
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "开显示失败");

    // 6. 开显示后等约 3 帧再开背光，避免露出面板上电过程
    vTaskDelay(pdMS_TO_TICKS(50));
    gpio_set_level(pin_bl, 1);

    // FL7703 驱动直接返回底层 DPI 面板句柄（仅覆写其操作函数），绘制面板即控制面板
    *out_panel = panel;
    if (out_ctrl) {
        *out_ctrl = panel;
    }
    if (out_io) {
        *out_io = io;
    }
    const uint32_t fps_x10 = (uint32_t)(((uint64_t)apll_real_hz * 10 + LCD_H_TOTAL * LCD_V_TOTAL / 2) /
                                        (LCD_H_TOTAL * LCD_V_TOTAL));
    ESP_LOGI(TAG, "✅ FL51277(10.2in GX1011S20217) MIPI LCD 初始化完成（%dx%d, RGB888, DPI APLL %lu.%02luMHz≈%lu.%luHz）",
             FL51277_10_2IN_H_RES, FL51277_10_2IN_V_RES, (unsigned long)(apll_real_hz / 1000000),
             (unsigned long)(apll_real_hz % 1000000 / 10000), (unsigned long)(fps_x10 / 10),
             (unsigned long)(fps_x10 % 10));
    return ESP_OK;
}

// ------------------------------------------------------------------
// TDDI 触摸（Sitronix 协议，I2C）
// ------------------------------------------------------------------
#define TP_I2C_PORT            I2C_NUM_0
#define TP_ADDR                0x55
#define TP_I2C_HZ              100000
#define TP_REG_FW_VERSION      0x0000
#define TP_REG_RESOLUTION      0x0005   // X 高/低、Y 高/低，各取低 14 位
#define TP_REG_MAX_TOUCHES     0x0009
#define TP_REG_FW_REVISION     0x000C
#define TP_REG_TOUCH_INFO      0x0010
#define TP_REG_MISC_INFO       0x00F0
#define TP_REG_CHIP_ID         0x00F4
#define TP_MISC_COORD_CHKSUM   0x10     // MISC_INFO：坐标包带校验和
#define TP_STATUS_RESET_REQ    0x80     // 报点头：固件请求复位芯片（ESD 自检失败）
#define TP_STATUS_WITH_COORD   0x08     // 报点头：本帧带坐标段
#define TP_POINT_BYTES         7
#define TP_MAX_POINTS          10
#define TP_REPORT_MAX          (TP_MAX_POINTS * TP_POINT_BYTES + 5)

// 🧪 1 = 打印前 20 帧原始报点与映射坐标（2026-10-19 实测触摸分辨率 440x1920 与显示一致，方向正确）
#ifndef FL51277_TOUCH_DUMP
#define FL51277_TOUCH_DUMP     0
#endif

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
static uint8_t s_tp_max_touches = TP_MAX_POINTS;
static bool s_tp_has_chksum = false;
static uint16_t s_tp_native_x = FL51277_10_2IN_H_RES;
static uint16_t s_tp_native_y = FL51277_10_2IN_V_RES;
static uint32_t s_tp_err_count = 0;
#if FL51277_TOUCH_DUMP
static uint32_t s_tp_frame_log_count = 0;   // 仅原始报点打印用
#endif

// 厂家写法：写 2 字节寄存器地址（带 STOP）→ 等 50µs → 单独读
static esp_err_t fl51277_touch_reg_read(uint16_t reg, uint8_t *data, size_t len)
{
    const uint8_t addr[2] = { (uint8_t)(reg >> 8), (uint8_t)reg };
    esp_err_t ret = i2c_master_transmit(s_tp_dev, addr, sizeof(addr), 50);
    if (ret != ESP_OK) {
        return ret;
    }
    esp_rom_delay_us(50);
    return i2c_master_receive(s_tp_dev, data, len, 50);
}

// 厂家 STChecksumCalculation：初值 0x5A，逐字节累加后把低字节循环左移 1 位
static uint8_t fl51277_touch_checksum(const uint8_t *data, size_t len)
{
    uint16_t sum = 0x5A;
    for (size_t i = 0; i < len; i++) {
        sum += data[i];
        uint8_t lo = (uint8_t)sum;
        lo = (uint8_t)((lo >> 7) | (lo << 1));
        sum = (uint16_t)((sum & 0xFF00) | lo);
    }
    return (uint8_t)sum;
}

static uint16_t fl51277_scale_axis(uint16_t raw, uint16_t native, uint16_t display)
{
    uint32_t v = (native == 0 || native == display) ? raw : ((uint32_t)raw * display) / native;
    return (uint16_t)(v < display ? v : display - 1);
}

static void IRAM_ATTR fl51277_touch_isr(void *arg)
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

static void fl51277_touch_task(void *arg)
{
    (void)arg;
    lcd_touch_recovery_t recovery = {0};
    uint8_t buf[TP_REPORT_MAX];
    const size_t read_len = (size_t)s_tp_max_touches * TP_POINT_BYTES + 5;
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

        const esp_err_t rd = fl51277_touch_reg_read(TP_REG_TOUCH_INFO, buf, read_len);
        if (rd != ESP_OK) {
            lcd_touch_recovery_mark_error(&recovery);
            if (++s_tp_err_count <= 5) {
                ESP_LOGW(TAG, "⚠️ 触摸读取报点失败（%lu/5）：%s，INT=%d",
                         (unsigned long)s_tp_err_count, esp_err_to_name(rd),
                         gpio_get_level(s_tp_int_pin));
            }
            continue;
        }

        if (s_tp_has_chksum) {
            // 厂家：头 4 字节必算；带坐标段时再加上全部触点字节
            const size_t chk_len = (buf[0] & TP_STATUS_WITH_COORD) ? read_len - 1 : 4;
            const uint8_t expect = fl51277_touch_checksum(buf, chk_len);
            if (expect != buf[read_len - 1]) {
                lcd_touch_recovery_mark_error(&recovery);
                if (++s_tp_err_count <= 5) {
                    ESP_LOGW(TAG, "⚠️ 触摸坐标校验和不符：期望 0x%02X，收到 0x%02X",
                             expect, buf[read_len - 1]);
                }
                continue;
            }
        }

        // 复位脚与 LCD 共用，不能单独复位触摸；只记录，本帧按抬起处理
        const bool reset_req = (buf[0] & TP_STATUS_RESET_REQ) != 0;
        if (reset_req && ++s_tp_err_count <= 5) {
            ESP_LOGW(TAG, "⚠️ 触摸固件请求复位（报点头 0x%02X），复位脚与 LCD 共用，暂不处理", buf[0]);
        }

        // LVGL 指针设备是单指针模型，只取第一个有效触点
        bool pressed = false;
        uint16_t raw_x = 0, raw_y = 0;
        int count = 0;
        for (int i = 0; !reset_req && i < s_tp_max_touches; i++) {
            const uint8_t *p = &buf[4 + i * TP_POINT_BYTES];
            if (!(p[0] & 0x80)) {
                continue;
            }
            if (count++ == 0) {
                raw_x = (uint16_t)(((p[0] & 0x3F) << 8) | p[1]);
                raw_y = (uint16_t)(((p[2] & 0x3F) << 8) | p[3]);
                pressed = true;
            }
        }
        const tp_point_t pt = {
            .x = fl51277_scale_axis(raw_x, s_tp_native_x, FL51277_10_2IN_H_RES),
            .y = fl51277_scale_axis(raw_y, s_tp_native_y, FL51277_10_2IN_V_RES),
        };

#if FL51277_TOUCH_DUMP
        if (s_tp_frame_log_count < 20) {
            ++s_tp_frame_log_count;
            ESP_LOGI(TAG, "🔍 触摸帧 %lu：头=0x%02X 点数=%d raw=(%u,%u) 映射=(%u,%u)",
                     (unsigned long)s_tp_frame_log_count, buf[0], count,
                     raw_x, raw_y, pt.x, pt.y);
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
static void fl51277_touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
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

// 读固件信息：分辨率、最大触点数、是否带校验和。只读不写，避免误改触摸固件状态。
static esp_err_t fl51277_touch_read_info(void)
{
    uint8_t ver[4] = {0}, rev[4] = {0}, res[4] = {0};
    uint8_t max_touches = 0, chip_id = 0, misc = 0;
    ESP_RETURN_ON_ERROR(fl51277_touch_reg_read(TP_REG_FW_VERSION, ver, sizeof(ver)), TAG,
                        "读取触摸固件版本失败");
    ESP_RETURN_ON_ERROR(fl51277_touch_reg_read(TP_REG_FW_REVISION, rev, sizeof(rev)), TAG,
                        "读取触摸固件修订号失败");
    ESP_RETURN_ON_ERROR(fl51277_touch_reg_read(TP_REG_RESOLUTION, res, sizeof(res)), TAG,
                        "读取触摸分辨率失败");
    ESP_RETURN_ON_ERROR(fl51277_touch_reg_read(TP_REG_MAX_TOUCHES, &max_touches, 1), TAG,
                        "读取最大触点数失败");
    ESP_RETURN_ON_ERROR(fl51277_touch_reg_read(TP_REG_CHIP_ID, &chip_id, 1), TAG,
                        "读取触摸芯片 ID 失败");
    ESP_RETURN_ON_ERROR(fl51277_touch_reg_read(TP_REG_MISC_INFO, &misc, 1), TAG,
                        "读取 Misc 信息失败");

    const uint16_t nx = (uint16_t)(((res[0] & 0x3F) << 8) | res[1]);
    const uint16_t ny = (uint16_t)(((res[2] & 0x3F) << 8) | res[3]);
    if (nx > 0 && ny > 0) {
        s_tp_native_x = nx;
        s_tp_native_y = ny;
    } else {
        ESP_LOGW(TAG, "⚠️ 触摸固件分辨率无效（%ux%u），按显示分辨率映射", nx, ny);
    }
    if (max_touches >= 1 && max_touches <= TP_MAX_POINTS) {
        s_tp_max_touches = max_touches;
    } else {
        ESP_LOGW(TAG, "⚠️ 最大触点数 %u 超出范围，按 %d 处理", max_touches, TP_MAX_POINTS);
    }
    s_tp_has_chksum = (misc & TP_MISC_COORD_CHKSUM) != 0;

    ESP_LOGI(TAG, "📜 触摸固件 版本=0x%02X 状态=0x%02X 修订=%X.%X.%X.%X 芯片ID=0x%02X Misc=0x%02X",
             ver[0], ver[1], rev[0], rev[1], rev[2], rev[3], chip_id, misc);
    ESP_LOGI(TAG, "📐 触摸分辨率 %ux%u，最大 %u 点，坐标校验和=%s",
             s_tp_native_x, s_tp_native_y, s_tp_max_touches, s_tp_has_chksum ? "有" : "无");
    return ESP_OK;
}

static void fl51277_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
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
                     a == TP_ADDR ? "（Sitronix 触摸）" :
                     a == 0x34    ? "（AXP2101 PMIC，勿写）" : "");
            found++;
        }
    }
    ESP_LOGI(TAG, "🔍 SDA=%d/SCL=%d 共 %d 个地址应答", pins->sda, pins->scl, found);

    // 只认 0x55：同总线的 AXP2101(0x34) 被误写可能切断整板供电
    if (i2c_master_probe(s_tp_bus, TP_ADDR, 100) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 触摸 0x%02X 无应答，跳过触摸（显示不受影响）；请查 6Pin 触摸座接线",
                 TP_ADDR);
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

    if (fl51277_touch_read_info() != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 触摸固件信息读取失败，跳过触摸（显示不受影响）");
        goto err_release_i2c;
    }

    // INT 低有效，厂家 Linux 驱动按下降沿触发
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
    if (gpio_isr_handler_add(pins->irq, fl51277_touch_isr, NULL) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 注册触摸中断失败");
        goto err_release_i2c;
    }
    if (xTaskCreate(fl51277_touch_task, "fl51277_tp", 4096, NULL, 5, &s_tp_task) != pdPASS) {
        ESP_LOGW(TAG, "⚠️ 触摸任务创建失败");
        gpio_isr_handler_remove(pins->irq);
        goto err_release_i2c;
    }

    // LVGL API 必须在 lvgl_port 锁内调用
    if (lvgl_port_lock(0)) {
        s_tp_indev = lv_indev_create();
        lv_indev_set_type(s_tp_indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_mode(s_tp_indev, LV_INDEV_MODE_EVENT);
        lv_indev_set_read_cb(s_tp_indev, fl51277_touch_read_cb);
        lv_indev_set_display(s_tp_indev, disp);
        lvgl_port_unlock();
    }
    ESP_LOGI(TAG, "✅ TDDI 触摸已挂到 LVGL（0x%02X, INT=IO%d, %dkHz）",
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
const lcd_panel_desc_t lcd_panel_fl51277_10_2in = {
    .video_id = "fl51277_10_2in",
    .name = "FL51277 10.2in",
    .h_res = FL51277_10_2IN_H_RES,
    .v_res = FL51277_10_2IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB888,
    // 开机为竖屏；横屏由 BOOT 键(GPIO35)切换，见 rotate_key.c。
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = fl51277_lcd_init,
    .touch_attach = fl51277_touch_attach,
};
