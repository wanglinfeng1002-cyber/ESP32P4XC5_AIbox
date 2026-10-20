// -*- coding: utf-8 -*-
// JD9366TC 10.25 寸 720x1920 MIPI-DSI 长条屏（INX A325，3 Power，In-Cell 触摸），
// 自包含为一份 lcd_panel_desc_t。同文件导出 12.3 寸 lcd_panel_jd9366tc_12_3in（高信
// GX123-40MB-A1+INCELL，同一颗 JD9366TC、同分辨率与时序，只换厂家初始化表）。
//
// 触摸：JD9366T In-Cell（16x45 通道），走面板 6Pin 触摸座的 I2C，协议按厂家
// 《jdchipset_JD0366TC_RK_IIC_01.C9》Linux 驱动移植（未定义 JD_I2C_SINGLE_MODE，走 BackDoor）：
//   - 7 位地址 0x68；每次寄存器访问前写 F2 AA 55 0F F0 68 进入 BackDoor，结束后写
//     F2 AA 88 00 00 00 退出；读为「F3 + 32 位大端地址 + 03」后 repeated start 读回；
//   - 芯片 ID 在 0x40008076（小端 16 位，期望 0x9032）；
//   - ERAM 0x20021000 为 section 就绪标志 0xA55A；ESRAM 表（0x200210D0 起，每项 8 字节
//     地址/长度小端）第 1 项为坐标报点地址与长度，DSRAM 表（0x20021004 起）第 1 项
//     FW_CFG 前 6 字节为触摸 X/Y 分辨率（小端 16 位）与 X/Y 通道数；
//   - 报点（默认非 V2 格式）：[0] 手指数，[3] 起每指 5 字节 X/Y 大端 16 位 + 面积，
//     坐标超出分辨率（含 0xFFFF）即该点无效；厂家未开 JD_REPORT_CHECKSUM，全 0/全 FF 帧丢弃。
// TP_RESET 与 LCD 共用 IO26，LCD 初始化时已复位；之后触摸侧不再翻转复位脚。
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
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_lcd_jd9366.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_commands.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "soc/mipi_dsi_host_reg.h"
#include "soc/soc.h"

#include "lcd_panel.h"
#include "touch_recovery.h"

static const char *TAG = "jd9366tc";   // 10.25/12.3 寸共用

// 规格书 1.2 为 8-bit color depth / 16.7M colors；2026-09-08 实测 0x0C=0x70，
// DPI 格式字段[6:4]=7，即 RGB888。主机原 RGB565 与其不匹配，默认改为全链路 RGB888。
//    24bpp 在 2 lane 上带宽更高（720x24/2/(796/80MHz) ≈ 868Mbps，仍在 1000Mbps 内），
//    但只能配 80MHz DPI；120MHz 下要 1103Mbps，超规格。
#ifndef JD9366TC_RGB888
#define JD9366TC_RGB888  1
#endif
#if JD9366TC_RGB888
#define LCD_BITS_PER_PIXEL              24
#define LCD_IO_COLOR_FORMAT             LCD_COLOR_FMT_RGB888
#define LCD_LV_COLOR_FORMAT             LV_COLOR_FORMAT_RGB888
#else
#define LCD_BITS_PER_PIXEL              16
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
// 12.3 寸（高信 GX123-40MB-A1+INCELL，同为 JD9366TC 720x1920）厂家初始化序列：
// 《12.3_JD9366_MIPI4L_260623》96 条由脚本转换（SSD_SEND 首参为命令、其余为参数，
// DCS_Short_Write_NP 为无参数写，Delay 并入上一条；BIST 注释块已剔除）。厂家原文为 4 Lane，
// 文末注释给出 2 Lane 写法（Page 08：0x5D=0x0D、0x5F=0x01），按原位置启用，共 99 条。
// ------------------------------------------------------------------
static const jd9366_lcd_init_cmd_t jd9366tc_12_3in_init_cmds[] = {
    {0x30, (uint8_t []){0x01}, 1, 0},
    {0x78, (uint8_t []){0x49, 0x61, 0x02, 0x00}, 4, 0},
    {0x30, (uint8_t []){0x02}, 1, 0},
    {0x31, (uint8_t []){0x44}, 1, 0},
    {0x32, (uint8_t []){0x10}, 1, 0},
    {0x33, (uint8_t []){0x51}, 1, 0},
    {0x3D, (uint8_t []){0x3C}, 1, 0},
    {0x3E, (uint8_t []){0xEF}, 1, 0},
    {0x3F, (uint8_t []){0x60}, 1, 0},
    {0x42, (uint8_t []){0x83}, 1, 0},
    {0x43, (uint8_t []){0x70}, 1, 0},
    {0x44, (uint8_t []){0x21}, 1, 0},
    {0x49, (uint8_t []){0xA8}, 1, 0},
    {0x40, (uint8_t []){0x38}, 1, 0},
    {0x4B, (uint8_t []){0x00}, 1, 0},
    {0x6A, (uint8_t []){0x55}, 1, 0},
    {0x6B, (uint8_t []){0xAB}, 1, 0},
    {0x6C, (uint8_t []){0x00, 0x00, 0x20, 0x20}, 4, 0},
    {0x6D, (uint8_t []){0x06}, 1, 0},
    {0x6E, (uint8_t []){0x0D}, 1, 0},
    {0x5A, (uint8_t []){0x23, 0x22, 0x23, 0x18, 0x2C, 0x21, 0x20, 0x08, 0x0A, 0x0C, 0x0E}, 11, 0},
    {0x5B, (uint8_t []){0x10, 0x12, 0x14, 0x16, 0x00, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23}, 11, 0},
    {0x5C, (uint8_t []){0x23, 0x22, 0x23, 0x19, 0x2D, 0x21, 0x20, 0x09, 0x0B, 0x0D, 0x0F}, 11, 0},
    {0x5D, (uint8_t []){0x11, 0x13, 0x15, 0x17, 0x01, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23}, 11, 0},
    {0x5E, (uint8_t []){0x23, 0x23, 0x22, 0x01, 0x2D, 0x21, 0x20, 0x17, 0x15, 0x13, 0x11}, 11, 0},
    {0x5F, (uint8_t []){0x0F, 0x0D, 0x0B, 0x09, 0x19, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23}, 11, 0},
    {0x60, (uint8_t []){0x23, 0x23, 0x22, 0x00, 0x2C, 0x21, 0x20, 0x16, 0x14, 0x12, 0x10}, 11, 0},
    {0x61, (uint8_t []){0x0E, 0x0C, 0x0A, 0x08, 0x18, 0x23, 0x23, 0x23, 0x23, 0x23, 0x23}, 11, 0},
    {0x68, (uint8_t []){0x80}, 1, 0},
    {0x64, (uint8_t []){0x40, 0x00, 0x00}, 3, 0},
    {0x65, (uint8_t []){0x40, 0x00, 0x00}, 3, 0},
    {0x6F, (uint8_t []){0x40, 0x00, 0x80}, 3, 0},
    {0x70, (uint8_t []){0x40, 0x00, 0x00}, 3, 0},
    {0x71, (uint8_t []){0x40, 0x00, 0x80}, 3, 0},
    {0x72, (uint8_t []){0x40, 0x00, 0x00}, 3, 0},
    {0x4C, (uint8_t []){0x20, 0x20}, 2, 0},
    {0x4E, (uint8_t []){0xFF, 0xFF}, 2, 0},
    {0x50, (uint8_t []){0x00, 0x00}, 2, 0},
    {0x55, (uint8_t []){0xFF, 0xFF}, 2, 0},
    {0x56, (uint8_t []){0x00, 0x00}, 2, 0},
    {0x57, (uint8_t []){0x00, 0x00}, 2, 0},
    {0x58, (uint8_t []){0xFF, 0xFF}, 2, 0},
    {0x66, (uint8_t []){0xFF, 0xFF}, 2, 0},
    {0x67, (uint8_t []){0xFF, 0xFF}, 2, 0},
    {0x30, (uint8_t []){0x07}, 1, 0},
    {0x31, (uint8_t []){0xC0}, 1, 0},
    {0x30, (uint8_t []){0x08}, 1, 0},
    {0x33, (uint8_t []){0x05}, 1, 0},
    {0x40, (uint8_t []){0x50}, 1, 0},
    {0x41, (uint8_t []){0x80}, 1, 0},
    {0x42, (uint8_t []){0x1A}, 1, 0},
    {0x47, (uint8_t []){0x0A}, 1, 0},
    {0x48, (uint8_t []){0x0C}, 1, 0},
    {0x50, (uint8_t []){0x14}, 1, 0},
    {0x5A, (uint8_t []){0xD0}, 1, 0},
    {0x5B, (uint8_t []){0x80}, 1, 0},
    {0x5C, (uint8_t []){0x72}, 1, 0},
    {0x62, (uint8_t []){0x04}, 1, 0},
    {0x65, (uint8_t []){0x5F}, 1, 0},
    {0x5E, (uint8_t []){0x00}, 1, 0},
    {0x73, (uint8_t []){0x01}, 1, 0},
    {0x30, (uint8_t []){0x0A}, 1, 0},
    {0x33, (uint8_t []){0x30}, 1, 0},
    {0x3F, (uint8_t []){0x53}, 1, 0},
    {0x40, (uint8_t []){0x22}, 1, 0},
    {0x47, (uint8_t []){0x20}, 1, 0},
    {0x48, (uint8_t []){0x80}, 1, 0},
    {0x49, (uint8_t []){0x03}, 1, 0},
    {0x46, (uint8_t []){0x00}, 1, 0},
    {0x40, (uint8_t []){0x22}, 1, 0},
    {0x30, (uint8_t []){0x0D}, 1, 0},
    {0x4A, (uint8_t []){0x80}, 1, 0},
    {0x30, (uint8_t []){0x0B}, 1, 0},
    {0x33, (uint8_t []){0x00, 0x4B}, 2, 0},
    {0x3C, (uint8_t []){0x00, 0x2C}, 2, 0},
    {0x43, (uint8_t []){0xAB}, 1, 0},
    {0x44, (uint8_t []){0x2B}, 1, 0},
    {0x3E, (uint8_t []){0x0E, 0x13, 0x1C, 0x23, 0x29}, 5, 0},
    {0x3F, (uint8_t []){0x49, 0x5E, 0x63, 0x6A, 0x64, 0x81, 0x87, 0x8D, 0x9C, 0x9A, 0xA1, 0xAA, 0xB8, 0xB7}, 14, 0},
    {0x40, (uint8_t []){0x55, 0x60, 0x67, 0x7B, 0x0E, 0x13, 0x1C, 0x23, 0x29}, 9, 0},
    {0x41, (uint8_t []){0x49, 0x5E, 0x63, 0x6A, 0x64, 0x81, 0x87, 0x8D, 0x9C, 0x9A, 0xA1, 0xAA, 0xB8, 0xB7}, 14, 0},
    {0x42, (uint8_t []){0x55, 0x60, 0x67, 0x7B}, 4, 0},
    {0x45, (uint8_t []){0x58}, 1, 0},
    {0x46, (uint8_t []){0x60}, 1, 0},
    {0x48, (uint8_t []){0x31}, 1, 0},
    {0x49, (uint8_t []){0x2D}, 1, 0},
    {0x4A, (uint8_t []){0x2B}, 1, 0},
    {0x30, (uint8_t []){0x0C}, 1, 0},
    {0x71, (uint8_t []){0x66}, 1, 0},
    {0x30, (uint8_t []){0x0D}, 1, 0},
    {0x4C, (uint8_t []){0x74}, 1, 0},
    {0x4A, (uint8_t []){0x80}, 1, 0},
    {0x30, (uint8_t []){0x08}, 1, 0},   // 2 Lane：厂家注释给出的 Page 08 配置
    {0x5D, (uint8_t []){0x0D}, 1, 0},   // 2L/3L 时序
    {0x5F, (uint8_t []){0x01}, 1, 0},   // 0x01=2 Lane（0x02=3 Lane，其余=4 Lane）
    {0x30, (uint8_t []){0x00}, 1, 0},
    {0x35, (uint8_t []){0x00}, 1, 0},
    {0x11, NULL, 0, 800},   // 厂家 DCS_Short_Write_NP，无参数
    {0x29, NULL, 0, 40},   // 厂家 DCS_Short_Write_NP，无参数
};

// ------------------------------------------------------------------
// 面板上电 + 初始化（10.25/12.3 寸共用，只有厂家初始化表不同）
// ------------------------------------------------------------------
static esp_err_t jd9366tc_lcd_init_common(const char *model,
                                          const jd9366_lcd_init_cmd_t *init_cmds, uint16_t init_cmds_size,
                                          gpio_num_t pin_rst, gpio_num_t pin_bl,
                                          const lcd_touch_pins_t *touch_pins,
                                          esp_lcd_panel_handle_t *out_panel,
                                          esp_lcd_panel_handle_t *out_ctrl,
                                          esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;   // 触摸在 touch_attach 里创建（共享复位已在本函数完成）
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
    // 组件宏写死 MIPI_DSI_PHY_CLK_SRC_DEFAULT（=PLL_F20M，仅 P4 <v3.0 可用），P4 v3.x 上会在
    // 建总线时 abort。填 0 由 IDF 按芯片版本自选；ESP-IDF v5.5.5 与 v6.1 已核对，升级时复核该回退逻辑。
    bus_config.phy_clk_src = 0;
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
#if JD9366TC_DISABLE_LP
        .flags.disable_lp = true,   // 消隐期保持连续 HS，不降 LP
#endif
    };

    // 5. 创建面板（复用 JD9366 驱动，喂本屏自己的命令表）
    const jd9366_vendor_config_t vendor_config = {
        .init_cmds = init_cmds,
        .init_cmds_size = init_cmds_size,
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
        // ESP-IDF v5.5.4 与 v6.1 的 mipi_dsi_hal_host_gen_read_short_packet() 都会切到命令模式，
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

    // 仅读主机 MMIO，不发送 DSI 读命令；字段含义按 ESP-IDF v5.5.4 / P4 v1.x 核对，
    // 当前随 v6.1 构建，升级 IDF 或换芯片版本时复核。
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
    ESP_LOGI(TAG, "✅ JD9366TC(%s) MIPI LCD 初始化完成（%dx%d, %s, DPI %dMHz≈%dHz，初始化表 %u 条）",
             model, JD9366TC_10_25IN_H_RES, JD9366TC_10_25IN_V_RES,
             JD9366TC_RGB888 ? "RGB888" : "RGB565", DPI_CLK_FREQ_MHZ,
             (DPI_CLK_FREQ_MHZ * 1000000) / (LCD_H_TOTAL * LCD_V_TOTAL), (unsigned)init_cmds_size);
    return ESP_OK;
}

static esp_err_t jd9366tc_10_25in_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                           const lcd_touch_pins_t *touch_pins,
                                           esp_lcd_panel_handle_t *out_panel,
                                           esp_lcd_panel_handle_t *out_ctrl,
                                           esp_lcd_panel_io_handle_t *out_io)
{
    return jd9366tc_lcd_init_common("10.25in INX A325", jd9366tc_init_cmds,
                                    sizeof(jd9366tc_init_cmds) / sizeof(jd9366tc_init_cmds[0]),
                                    pin_rst, pin_bl, touch_pins, out_panel, out_ctrl, out_io);
}

static esp_err_t jd9366tc_12_3in_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                          const lcd_touch_pins_t *touch_pins,
                                          esp_lcd_panel_handle_t *out_panel,
                                          esp_lcd_panel_handle_t *out_ctrl,
                                          esp_lcd_panel_io_handle_t *out_io)
{
    return jd9366tc_lcd_init_common("12.3in GX123-40MB-A1", jd9366tc_12_3in_init_cmds,
                                    sizeof(jd9366tc_12_3in_init_cmds) / sizeof(jd9366tc_12_3in_init_cmds[0]),
                                    pin_rst, pin_bl, touch_pins, out_panel, out_ctrl, out_io);
}

// ------------------------------------------------------------------
// JD9366T In-Cell 触摸（Jadard BackDoor 协议，I2C）
// ------------------------------------------------------------------
#define TP_I2C_PORT             I2C_NUM_0
#define TP_ADDR                 0x68
#define TP_I2C_HZ               400000
#define TP_I2C_TIMEOUT_MS       50
#define TP_CHIP_ID              0x9032
#define TP_REG_CHIP_ID          0x40008076u
#define TP_REG_SOC_RESET        0x40008004u   // 写 0xA5 复位触摸 SoC
#define TP_REG_POR_INIT         0x40008081u   // 写 0x00 清 POR
#define TP_ERAM_BASE            0x20021000u   // section 就绪标志（0xA55A）
#define TP_SECTION_READY        0xA55A
#define TP_DSRAM_INFO_ADDR      (TP_ERAM_BASE + 4)            // DSRAM 表：每项 8 字节，最多 25 项
#define TP_ESRAM_INFO_ADDR      (TP_DSRAM_INFO_ADDR + 25 * 8 + 4)
#define TP_REPORT_MAX           128
#define TP_FINGER_BYTES         5
#define TP_COORD_OFFSET         3
#define TP_MAX_FINGERS          10

// 🧪 1 = 打印前 20 帧原始报点与映射坐标（2026-10-19 实测固件分辨率 720x1920 与显示一致，方向正确）
#ifndef JD9366TC_TOUCH_DUMP
#define JD9366TC_TOUCH_DUMP     0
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
static uint32_t s_tp_report_addr = 0;
static uint16_t s_tp_report_len = 0;
static uint16_t s_tp_native_x = JD9366TC_10_25IN_H_RES;
static uint16_t s_tp_native_y = JD9366TC_10_25IN_V_RES;
static bool s_tp_swap_xy = false;
static uint32_t s_tp_err_count = 0;
#if JD9366TC_TOUCH_DUMP
static uint32_t s_tp_frame_log_count = 0;   // 仅原始报点打印用
#endif

static esp_err_t jd9366tc_tp_write_raw(const uint8_t *buf, size_t len)
{
    return i2c_master_transmit(s_tp_dev, buf, len, TP_I2C_TIMEOUT_MS);
}

static esp_err_t jd9366tc_tp_backdoor(bool enter)
{
    static const uint8_t enter_cmd[] = {0xF2, 0xAA, 0x55, 0x0F, 0xF0, 0x68};
    static const uint8_t exit_cmd[] = {0xF2, 0xAA, 0x88, 0x00, 0x00, 0x00};
    return jd9366tc_tp_write_raw(enter ? enter_cmd : exit_cmd, sizeof(enter_cmd));
}

// 厂家 jd9366t_ReadRegMulti：进 BackDoor → F3 读 → 退 BackDoor
static esp_err_t jd9366tc_tp_reg_read(uint32_t addr, uint8_t *data, size_t len)
{
    const uint8_t cmd[] = {0xF3, (uint8_t)(addr >> 24), (uint8_t)(addr >> 16),
                           (uint8_t)(addr >> 8), (uint8_t)addr, 0x03};
    esp_err_t ret = jd9366tc_tp_backdoor(true);
    if (ret == ESP_OK) {
        ret = i2c_master_transmit_receive(s_tp_dev, cmd, sizeof(cmd), data, len, TP_I2C_TIMEOUT_MS);
    }
    const esp_err_t ex = jd9366tc_tp_backdoor(false);
    return ret != ESP_OK ? ret : ex;
}

static esp_err_t jd9366tc_tp_reg_write_u8(uint32_t addr, uint8_t value)
{
    const uint8_t cmd[] = {0xF2, (uint8_t)(addr >> 24), (uint8_t)(addr >> 16),
                           (uint8_t)(addr >> 8), (uint8_t)addr, 0x03, value};
    esp_err_t ret = jd9366tc_tp_backdoor(true);
    if (ret == ESP_OK) {
        ret = jd9366tc_tp_write_raw(cmd, sizeof(cmd));
    }
    const esp_err_t ex = jd9366tc_tp_backdoor(false);
    return ret != ESP_OK ? ret : ex;
}

static inline uint32_t jd9366tc_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// 等触摸固件把 section 信息就绪（ERAM 首字为 0xA55A），再取报点地址与分辨率
static esp_err_t jd9366tc_tp_load_section_info(uint32_t timeout_ms)
{
    uint8_t ready[2] = {0};
    uint32_t waited = 0;
    while (true) {
        ESP_RETURN_ON_ERROR(jd9366tc_tp_reg_read(TP_ERAM_BASE, ready, sizeof(ready)), TAG,
                            "读取触摸 section 就绪标志失败");
        if ((uint16_t)(ready[0] | (ready[1] << 8)) == TP_SECTION_READY) {
            break;
        }
        if (waited >= timeout_ms) {
            ESP_LOGW(TAG, "⚠️ 触摸 section 信息未就绪（读到 0x%02X%02X）", ready[1], ready[0]);
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        waited += 10;
    }

    uint8_t esram[16] = {0};
    ESP_RETURN_ON_ERROR(jd9366tc_tp_reg_read(TP_ESRAM_INFO_ADDR, esram, sizeof(esram)), TAG,
                        "读取触摸 ESRAM 表失败");
    s_tp_report_addr = jd9366tc_le32(&esram[8]);
    const uint32_t report_len = jd9366tc_le32(&esram[12]);
    ESP_RETURN_ON_FALSE((s_tp_report_addr & 0xFFF00000u) == 0x20000000u &&
                        report_len >= TP_COORD_OFFSET + TP_FINGER_BYTES && report_len <= TP_REPORT_MAX,
                        ESP_ERR_INVALID_RESPONSE, TAG, "触摸报点地址/长度异常：0x%08" PRIX32 " / %" PRIu32,
                        s_tp_report_addr, report_len);
    s_tp_report_len = (uint16_t)report_len;

    uint8_t dsram[16] = {0};
    uint8_t cfg[6] = {0};
    if (jd9366tc_tp_reg_read(TP_DSRAM_INFO_ADDR, dsram, sizeof(dsram)) == ESP_OK &&
        jd9366tc_tp_reg_read(jd9366tc_le32(&dsram[8]), cfg, sizeof(cfg)) == ESP_OK) {
        const uint16_t nx = (uint16_t)(cfg[0] | (cfg[1] << 8));
        const uint16_t ny = (uint16_t)(cfg[2] | (cfg[3] << 8));
        if (nx > 0 && ny > 0 && nx < 8192 && ny < 8192) {
            s_tp_native_x = nx;
            s_tp_native_y = ny;
        }
        ESP_LOGI(TAG, "📐 触摸固件分辨率 %ux%u，通道 %ux%u", nx, ny, cfg[4], cfg[5]);
    } else {
        ESP_LOGW(TAG, "⚠️ 读取触摸 FW_CFG 失败，按显示分辨率映射");
    }
    // 固件坐标系为横向（X 长边）而显示为竖屏时交换 XY
    s_tp_swap_xy = (s_tp_native_x > s_tp_native_y) != (JD9366TC_10_25IN_H_RES > JD9366TC_10_25IN_V_RES);
    ESP_LOGI(TAG, "📍 报点地址 0x%08" PRIX32 "，长度 %u 字节%s", s_tp_report_addr, s_tp_report_len,
             s_tp_swap_xy ? "，XY 交换" : "");
    return ESP_OK;
}

static uint16_t jd9366tc_scale_axis(uint16_t raw, uint16_t native, uint16_t display)
{
    uint32_t v = (native == 0 || native == display) ? raw : ((uint32_t)raw * display) / native;
    return (uint16_t)(v < display ? v : display - 1);
}

static void IRAM_ATTR jd9366tc_tp_isr(void *arg)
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

static void jd9366tc_tp_task(void *arg)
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

        const esp_err_t rd = jd9366tc_tp_reg_read(s_tp_report_addr, buf, s_tp_report_len);
        if (rd != ESP_OK) {
            lcd_touch_recovery_mark_error(&recovery);
            if (++s_tp_err_count <= 5) {
                ESP_LOGW(TAG, "⚠️ 读取触摸报点失败（%lu/5）：%s，INT=%d", (unsigned long)s_tp_err_count,
                         esp_err_to_name(rd), gpio_get_level(s_tp_int_pin));
            }
            continue;
        }

        // 厂家 jadard_err_ctrl：整帧全 0 或全 0xFF 视为无效帧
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
            .x = jd9366tc_scale_axis(dx, nx, JD9366TC_10_25IN_H_RES),
            .y = jd9366tc_scale_axis(dy, ny, JD9366TC_10_25IN_V_RES),
        };

#if JD9366TC_TOUCH_DUMP
        if (s_tp_frame_log_count < 20) {
            ++s_tp_frame_log_count;
            ESP_LOGI(TAG, "🔍 触摸帧 %lu：指数=%u 有效=%d raw=(%u,%u) 映射=(%u,%u)",
                     (unsigned long)s_tp_frame_log_count, buf[0], count, raw_x, raw_y, pt.x, pt.y);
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
static void jd9366tc_tp_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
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

static void jd9366tc_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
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
        ESP_LOGW(TAG, "⚠️ 触摸 0x%02X 无应答，跳过触摸（显示不受影响）；请查 6Pin 触摸座接线", TP_ADDR);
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
    if (jd9366tc_tp_reg_read(TP_REG_CHIP_ID, id, sizeof(id)) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 读取触摸芯片 ID 失败，跳过触摸");
        goto err_release_i2c;
    }
    const uint16_t chip_id = (uint16_t)(id[0] | (id[1] << 8));
    ESP_LOGI(TAG, "🔍 触摸芯片 ID 0x%04X（期望 0x%04X）", chip_id, TP_CHIP_ID);

    // section 未就绪时按厂家 SoftReset 流程复位触摸 SoC（不碰共享复位脚）后再等一次
    if (jd9366tc_tp_load_section_info(300) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 触摸固件未就绪，执行触摸 SoC 软复位");
        jd9366tc_tp_reg_write_u8(TP_REG_SOC_RESET, 0xA5);
        vTaskDelay(pdMS_TO_TICKS(100));
        jd9366tc_tp_reg_write_u8(TP_REG_POR_INIT, 0x00);
        if (jd9366tc_tp_load_section_info(1000) != ESP_OK) {
            ESP_LOGW(TAG, "⚠️ 触摸固件信息仍不可用，跳过触摸（显示不受影响）");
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
    if (gpio_isr_handler_add(pins->irq, jd9366tc_tp_isr, NULL) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 注册触摸中断失败");
        goto err_release_i2c;
    }
    if (xTaskCreate(jd9366tc_tp_task, "jd9366tc_tp", 4096, NULL, 5, &s_tp_task) != pdPASS) {
        ESP_LOGW(TAG, "⚠️ 触摸任务创建失败");
        gpio_isr_handler_remove(pins->irq);
        goto err_release_i2c;
    }

    // LVGL API 必须在 lvgl_port 锁内调用
    if (lvgl_port_lock(0)) {
        s_tp_indev = lv_indev_create();
        lv_indev_set_type(s_tp_indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_mode(s_tp_indev, LV_INDEV_MODE_EVENT);
        lv_indev_set_read_cb(s_tp_indev, jd9366tc_tp_read_cb);
        lv_indev_set_display(s_tp_indev, disp);
        lvgl_port_unlock();
    }
    ESP_LOGI(TAG, "✅ JD9366T In-Cell 触摸已挂到 LVGL（0x%02X, INT=IO%d, %dkHz）",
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
const lcd_panel_desc_t lcd_panel_jd9366tc_10_25in = {
    .video_id = "jd9366tc_10_25in",
    .name = "JD9366TC 10.25in",
    .h_res = JD9366TC_10_25IN_H_RES,
    .v_res = JD9366TC_10_25IN_V_RES,
    .color_format = LCD_LV_COLOR_FORMAT,
    // 开机为竖屏；横屏由 BOOT 键(GPIO35)切换，见 rotate_key.c。
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = jd9366tc_10_25in_lcd_init,
    .touch_attach = jd9366tc_touch_attach,
};

// 12.3 寸：同一颗 JD9366TC、同分辨率与时序，只换厂家初始化表；触摸同为 JD9366T In-Cell
const lcd_panel_desc_t lcd_panel_jd9366tc_12_3in = {
    .video_id = "jd9366tc_12_3in",
    .name = "JD9366TC 12.3in",
    .h_res = JD9366TC_10_25IN_H_RES,
    .v_res = JD9366TC_10_25IN_V_RES,
    .color_format = LCD_LV_COLOR_FORMAT,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = jd9366tc_12_3in_lcd_init,
    .touch_attach = jd9366tc_touch_attach,
};
