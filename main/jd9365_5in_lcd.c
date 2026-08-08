// -*- coding: utf-8 -*-
// JD9365 5 寸 720x1280 MIPI-DSI（8862A 模组 + FT6336U 触摸），自包含为一份 lcd_panel_desc_t。
//
// 初始化序列来自厂家《5.0--8862A初始化.txt》，由脚本逐条转换生成（191 条），未手抄。
// 厂家原文是 SSD2828 桥接芯片的写法，转换时做了两处结构性处理：
//   - SSD_Single(cmd,param) → 单参数 DCS 写；SSD_CMD + Delayms → 无参命令带延时；
//   - SSD_Start/SSD_Stop/Solomon_VMD(0xBD) 是桥接芯片自身的包装（Packet Size 设置等），
//     不是面板命令，P4 直连 DSI 不需要，已剔除。
// 命令内容与顺序逐字保留，未做任何值上的修改（与 4 寸圆屏那块不同，这份的 lane
// 设置 0x80=0x01 厂家已正确写成 2lane）。
//
// 时序推导（厂家只给了垂直参数，水平由主机侧定）：
//   分辨率：0x40 RSO=0x04 → 720 宽；0x41 LN=0xA0 → 1280 行
//   垂直：0x43 VFP=0x10(16)、0x44 VBP=0x17(厂家注 24)，VSA 取 4
//        → vtotal = 1280+16+24+4 = 1324
//   水平：沿用同系列 JD9365 面板的 HSA20/HBP20/HFP40 → htotal = 800
//   像素时钟：DPI 默认源 PLL_F240M 只能整数分频，取 80MHz(=240/3)；
//        为保持面板标称行时间 12.7us(0x42 SLT)，htotal = 80x12.7 = 1016，
//        水平 porch 合计 296 → HSA40/HBP136/HFP120；
//        刷新率 = 80MHz/(1016x1324) ≈ 59.5Hz
//   lane 速率：下限 80x16bpp/2lane = 640Mbps，取组件预设 1500Mbps
//        （本仓库 10.1 寸 JD9365 用的同一预设，本 SoC 已验证）

// 触摸现状（2026-08-08）：原理图 TP_SDA=IO28 / TP_SCL=IO29，与本工程配置一致，
// 但实测该总线上只有 0x34 应答（疑似 AXP 系 PMIC），0x38/0x48 均无 FT6336 响应，
// 换引脚组合、补复位时序均无效 → 判定为硬件侧问题，待厂家支持。代码已就位：
// 探到已知地址即自动启用触摸，探不到只告警并跳过，不影响显示。

#include "jd9365_5in_lcd.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_lcd_jd9365.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_ft6336u.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"

#include "lcd_panel.h"

static const char *TAG = "jd9365_5in";

// ============ MIPI DSI / DPI 参数 ============
#define LCD_BIT_PER_PIXEL               16
#define LCD_MIPI_DSI_LANE_NUM           2
// ⚠️ 必须是 PLL_F240M(默认源) 的整数分频：240/80=3。给 64 时分频算不整（3.75），
//    实际时钟被取整，与 host 侧按 64MHz 配的视频时序错位 → bridge 送出的画面
//    面板认不出（实测整屏深蓝，而 host 图案发生器生成的彩条不受影响）。
#define DPI_CLK_FREQ_MHZ                80
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

// ============ 触摸（FT6336U）============
#define TP_I2C_PORT        I2C_NUM_0
#define TP_I2C_HZ          400000
#define TP_SENSITIVITY     4
// 地址不确定：标准件 0x38，本仓库 4 寸屏那颗是定制的 0x48。
// ⚠️ esp_touch_ft6336u_new 在芯片完全无应答时**依然返回 ESP_OK**（只打 warning），
//    所以不能靠它的返回值试地址，必须先自己扫总线拿到真实地址。
static const uint8_t s_tp_addr_candidates[] = { 0x38, 0x48 };

static esp_ldo_channel_handle_t s_phy_ldo = NULL;
static esp_touch_ft6336u_handle_t s_touch = NULL;

// ------------------------------------------------------------------
// 厂家初始化序列（191 条，逐条转换自规格书，勿凭直觉改）
// ------------------------------------------------------------------
static const jd9365_lcd_init_cmd_t lcd_init_cmds[] = {
    {0xE0, (uint8_t[]){0x00}, 1, 0},
    {0xE1, (uint8_t[]){0x93}, 1, 0},
    {0xE2, (uint8_t[]){0x65}, 1, 0},
    {0xE3, (uint8_t[]){0xF8}, 1, 0},
    {0x80, (uint8_t[]){0x01}, 1, 0},  // 2lane
    {0xE0, (uint8_t[]){0x01}, 1, 0},
    {0x00, (uint8_t[]){0x00}, 1, 0},
    {0x01, (uint8_t[]){0x62}, 1, 0},
    {0x03, (uint8_t[]){0x10}, 1, 0},
    {0x04, (uint8_t[]){0x6A}, 1, 0},
    {0x17, (uint8_t[]){0x00}, 1, 0},
    {0x18, (uint8_t[]){0xDF}, 1, 0},  // VGMP=4.9V
    {0x19, (uint8_t[]){0x01}, 1, 0},  // VGSP=0.3V
    {0x1A, (uint8_t[]){0x00}, 1, 0},
    {0x1B, (uint8_t[]){0xDF}, 1, 0},  // VGMN=-4.9V
    {0x1C, (uint8_t[]){0x01}, 1, 0},  // VGSN=0.3V
    {0x24, (uint8_t[]){0xFE}, 1, 0},
    {0x37, (uint8_t[]){0x09}, 1, 0},  // SS=1,BGR=1
    {0x38, (uint8_t[]){0x04}, 1, 0},  // JDT=100 column inversion
    {0x39, (uint8_t[]){0x08}, 1, 0},  // RGB_N_EQ1
    {0x3A, (uint8_t[]){0x12}, 1, 0},  // RGB_N_EQ2
    {0x3C, (uint8_t[]){0x78}, 1, 0},  // SET EQ3 for TE_H
    {0x3D, (uint8_t[]){0xFF}, 1, 0},
    {0x3E, (uint8_t[]){0xFF}, 1, 0},
    {0x3F, (uint8_t[]){0xFF}, 1, 0},
    {0x40, (uint8_t[]){0x04}, 1, 0},  // RSO 04h=720, 05h=768, 06h=800
    {0x41, (uint8_t[]){0xA0}, 1, 0},  // LN=640->1280 line
    {0x42, (uint8_t[]){0x7F}, 1, 0},  // SLT=12.7us
    {0x43, (uint8_t[]){0x10}, 1, 0},  // VFP
    {0x44, (uint8_t[]){0x17}, 1, 0},  // VBP =24
    {0x45, (uint8_t[]){0x40}, 1, 0},
    {0x55, (uint8_t[]){0x02}, 1, 0},  // DCDCM=0011, JD5001
    {0x57, (uint8_t[]){0x69}, 1, 0},
    {0x59, (uint8_t[]){0x2A}, 1, 0},  // VCL = -2.7V, AVEE=-5.5V
    {0x5A, (uint8_t[]){0x1A}, 1, 0},  // VGH = +12.2V
    {0x5B, (uint8_t[]){0x1A}, 1, 0},  // VGL = -12.2V
    {0x5D, (uint8_t[]){0x7F}, 1, 0},  // 0x7F    //0x7F
    {0x5E, (uint8_t[]){0x67}, 1, 0},  // 0x67    //0x65
    {0x5F, (uint8_t[]){0x58}, 1, 0},  // 0x58    //0x55
    {0x60, (uint8_t[]){0x4B}, 1, 0},  // 0x4B    //0x47
    {0x61, (uint8_t[]){0x47}, 1, 0},  // 0x47    //0x42
    {0x62, (uint8_t[]){0x39}, 1, 0},  // 0x39    //0x32
    {0x63, (uint8_t[]){0x3D}, 1, 0},  // 0x3D    //0x36
    {0x64, (uint8_t[]){0x25}, 1, 0},  // 0x25    //0x1D
    {0x65, (uint8_t[]){0x3D}, 1, 0},  // 0x3D    //0x36
    {0x66, (uint8_t[]){0x3C}, 1, 0},  // 0x3C    //0x34
    {0x67, (uint8_t[]){0x3C}, 1, 0},  // 0x3C    //0x35
    {0x68, (uint8_t[]){0x5B}, 1, 0},  // 0x5B    //0x51
    {0x69, (uint8_t[]){0x4A}, 1, 0},  // 0x4A    //0x3D
    {0x6A, (uint8_t[]){0x50}, 1, 0},  // 0x50    //0x40
    {0x6B, (uint8_t[]){0x42}, 1, 0},  // 0x42    //0x31
    {0x6C, (uint8_t[]){0x3B}, 1, 0},  // 0x3B    //0x2C
    {0x6D, (uint8_t[]){0x2D}, 1, 0},  // 0x2D    //0x1F
    {0x6E, (uint8_t[]){0x19}, 1, 0},  // 0x19    //0x0E
    {0x6F, (uint8_t[]){0x00}, 1, 0},  // 0x00    //0x00
    {0x70, (uint8_t[]){0x7F}, 1, 0},  // 0x7F    //0x7F
    {0x71, (uint8_t[]){0x67}, 1, 0},  // 0x67    //0x65
    {0x72, (uint8_t[]){0x58}, 1, 0},  // 0x58    //0x55
    {0x73, (uint8_t[]){0x4B}, 1, 0},  // 0x4B    //0x47
    {0x74, (uint8_t[]){0x47}, 1, 0},  // 0x47    //0x42
    {0x75, (uint8_t[]){0x39}, 1, 0},  // 0x39    //0x32
    {0x76, (uint8_t[]){0x3D}, 1, 0},  // 0x3D    //0x36
    {0x77, (uint8_t[]){0x25}, 1, 0},  // 0x25    //0x1D
    {0x78, (uint8_t[]){0x3D}, 1, 0},  // 0x3D    //0x36
    {0x79, (uint8_t[]){0x3C}, 1, 0},  // 0x3C    //0x34
    {0x7A, (uint8_t[]){0x3C}, 1, 0},  // 0x3C    //0x35
    {0x7B, (uint8_t[]){0x5B}, 1, 0},  // 0x5B    //0x51
    {0x7C, (uint8_t[]){0x4A}, 1, 0},  // 0x4A    //0x3D
    {0x7D, (uint8_t[]){0x50}, 1, 0},  // 0x50    //0x40
    {0x7E, (uint8_t[]){0x42}, 1, 0},  // 0x42    //0x31
    {0x7F, (uint8_t[]){0x3B}, 1, 0},  // 0x3B    //0x2C
    {0x80, (uint8_t[]){0x2D}, 1, 0},  // 0x2D    //0x1F
    {0x81, (uint8_t[]){0x19}, 1, 0},  // 0x19    //0x0E
    {0x82, (uint8_t[]){0x00}, 1, 0},  // 0x00    //0x00
    {0xE0, (uint8_t[]){0x02}, 1, 0},
    {0x00, (uint8_t[]){0x5F}, 1, 0},  // GCL
    {0x01, (uint8_t[]){0x5F}, 1, 0},  // VSS->VGL
    {0x02, (uint8_t[]){0x44}, 1, 0},  // CLK1->CKV0
    {0x03, (uint8_t[]){0x46}, 1, 0},  // CKK3->CKV2
    {0x04, (uint8_t[]){0x48}, 1, 0},  // CLK5->CKV4
    {0x05, (uint8_t[]){0x4A}, 1, 0},  // CLK7->CKV6
    {0x06, (uint8_t[]){0x5F}, 1, 0},  // VGL
    {0x07, (uint8_t[]){0x5F}, 1, 0},  // VGL
    {0x08, (uint8_t[]){0x5F}, 1, 0},  // VGL
    {0x09, (uint8_t[]){0x5F}, 1, 0},  // NC
    {0x0A, (uint8_t[]){0x5F}, 1, 0},  // NC
    {0x0B, (uint8_t[]){0x5F}, 1, 0},  // NC //
    {0x0C, (uint8_t[]){0x5F}, 1, 0},  // NC
    {0x0D, (uint8_t[]){0x5F}, 1, 0},  // NC
    {0x0E, (uint8_t[]){0x5F}, 1, 0},  // NC //
    {0x0F, (uint8_t[]){0x5F}, 1, 0},  // NC
    {0x10, (uint8_t[]){0x5F}, 1, 0},  // NC
    {0x11, (uint8_t[]){0x5F}, 1, 0},  // NC //
    {0x12, (uint8_t[]){0x5E}, 1, 0},  // GCH
    {0x13, (uint8_t[]){0x5E}, 1, 0},  // VDD->VGH
    {0x14, (uint8_t[]){0x40}, 1, 0},  // STV1
    {0x15, (uint8_t[]){0x42}, 1, 0},  // STV3
    {0x16, (uint8_t[]){0x5F}, 1, 0},  // GCL
    {0x17, (uint8_t[]){0x5F}, 1, 0},  // VSS->VGL
    {0x18, (uint8_t[]){0x45}, 1, 0},  // CLK2->CKV1
    {0x19, (uint8_t[]){0x47}, 1, 0},  // CKK4->CKV3
    {0x1A, (uint8_t[]){0x49}, 1, 0},  // CLK6->CKV5
    {0x1B, (uint8_t[]){0x4B}, 1, 0},  // CLK8->CKV7
    {0x1C, (uint8_t[]){0x5F}, 1, 0},  // VGL
    {0x1D, (uint8_t[]){0x5F}, 1, 0},  // VGL
    {0x1E, (uint8_t[]){0x5F}, 1, 0},  // VGL
    {0x1F, (uint8_t[]){0x5F}, 1, 0},  // NC
    {0x20, (uint8_t[]){0x5F}, 1, 0},  // NC
    {0x21, (uint8_t[]){0x5F}, 1, 0},  // NC //
    {0x22, (uint8_t[]){0x5F}, 1, 0},  // NC
    {0x23, (uint8_t[]){0x5F}, 1, 0},  // NC
    {0x24, (uint8_t[]){0x5F}, 1, 0},  // NC //
    {0x25, (uint8_t[]){0x5F}, 1, 0},  // NC
    {0x26, (uint8_t[]){0x5F}, 1, 0},  // NC
    {0x27, (uint8_t[]){0x5F}, 1, 0},  // NC //
    {0x28, (uint8_t[]){0x5E}, 1, 0},  // GCH
    {0x29, (uint8_t[]){0x5E}, 1, 0},  // VDD->VGH
    {0x2A, (uint8_t[]){0x41}, 1, 0},  // STV2
    {0x2B, (uint8_t[]){0x43}, 1, 0},  // STV4
    {0x2C, (uint8_t[]){0x1F}, 1, 0},  // GCL
    {0x2D, (uint8_t[]){0x1E}, 1, 0},  // VSS->VGH
    {0x2E, (uint8_t[]){0x0B}, 1, 0},  // CLK1->CKV7
    {0x2F, (uint8_t[]){0x09}, 1, 0},  // CKK3->CKV5
    {0x30, (uint8_t[]){0x07}, 1, 0},  // CLK5->CKV3
    {0x31, (uint8_t[]){0x05}, 1, 0},  // CLK7->CKV1
    {0x32, (uint8_t[]){0x1F}, 1, 0},  // VGL
    {0x33, (uint8_t[]){0x1F}, 1, 0},  // VGL
    {0x34, (uint8_t[]){0x1F}, 1, 0},  // VGL
    {0x35, (uint8_t[]){0x1F}, 1, 0},  // NC
    {0x36, (uint8_t[]){0x1F}, 1, 0},  // NC
    {0x37, (uint8_t[]){0x1F}, 1, 0},  // NC //
    {0x38, (uint8_t[]){0x1F}, 1, 0},  // NC
    {0x39, (uint8_t[]){0x1F}, 1, 0},  // NC
    {0x3A, (uint8_t[]){0x1F}, 1, 0},  // NC //
    {0x3B, (uint8_t[]){0x1F}, 1, 0},  // NC
    {0x3C, (uint8_t[]){0x1F}, 1, 0},  // NC
    {0x3D, (uint8_t[]){0x1F}, 1, 0},  // NC //
    {0x3E, (uint8_t[]){0x1E}, 1, 0},  // GCH
    {0x3F, (uint8_t[]){0x1F}, 1, 0},  // VDD->VGL
    {0x40, (uint8_t[]){0x03}, 1, 0},  // STV1
    {0x41, (uint8_t[]){0x01}, 1, 0},  // STV3
    {0x42, (uint8_t[]){0x1F}, 1, 0},  // GCL
    {0x43, (uint8_t[]){0x1E}, 1, 0},  // VSS->VGH
    {0x44, (uint8_t[]){0x0A}, 1, 0},  // CLK2->CKV6
    {0x45, (uint8_t[]){0x08}, 1, 0},  // CKK4->CKV4
    {0x46, (uint8_t[]){0x06}, 1, 0},  // CLK6->CKV2
    {0x47, (uint8_t[]){0x04}, 1, 0},  // CLK8->CKV0
    {0x48, (uint8_t[]){0x1F}, 1, 0},  // VGL
    {0x49, (uint8_t[]){0x1F}, 1, 0},  // VGL
    {0x4A, (uint8_t[]){0x1F}, 1, 0},  // VGL
    {0x4B, (uint8_t[]){0x1F}, 1, 0},  // NC
    {0x4C, (uint8_t[]){0x1F}, 1, 0},  // NC
    {0x4D, (uint8_t[]){0x1F}, 1, 0},  // NC //
    {0x4E, (uint8_t[]){0x1F}, 1, 0},  // NC
    {0x4F, (uint8_t[]){0x1F}, 1, 0},  // NC
    {0x50, (uint8_t[]){0x1F}, 1, 0},  // NC //
    {0x51, (uint8_t[]){0x1F}, 1, 0},  // NC
    {0x52, (uint8_t[]){0x1F}, 1, 0},  // NC
    {0x53, (uint8_t[]){0x1F}, 1, 0},  // NC //
    {0x54, (uint8_t[]){0x1E}, 1, 0},  // GCH
    {0x55, (uint8_t[]){0x1F}, 1, 0},  // VDD->VGL
    {0x56, (uint8_t[]){0x02}, 1, 0},  // STV2
    {0x57, (uint8_t[]){0x00}, 1, 0},  // STV4
    {0x58, (uint8_t[]){0x40}, 1, 0},
    {0x59, (uint8_t[]){0x00}, 1, 0},
    {0x5A, (uint8_t[]){0x00}, 1, 0},
    {0x5B, (uint8_t[]){0x30}, 1, 0},
    {0x5C, (uint8_t[]){0x0B}, 1, 0},  // STV_S0
    {0x5D, (uint8_t[]){0x30}, 1, 0},
    {0x5E, (uint8_t[]){0x01}, 1, 0},
    {0x5F, (uint8_t[]){0x02}, 1, 0},
    {0x63, (uint8_t[]){0x06}, 1, 0},
    {0x64, (uint8_t[]){0x6A}, 1, 0},  // SETV_OFF
    {0x67, (uint8_t[]){0x73}, 1, 0},
    {0x68, (uint8_t[]){0x0D}, 1, 0},  // CKV_S0
    {0x69, (uint8_t[]){0x06}, 1, 0},
    {0x6A, (uint8_t[]){0x6A}, 1, 0},  // CKV_OFF,61(GOE=2.9)
    {0x6B, (uint8_t[]){0x10}, 1, 0},
    {0x6C, (uint8_t[]){0x00}, 1, 0},
    {0x6D, (uint8_t[]){0x04}, 1, 0},
    {0x6E, (uint8_t[]){0x04}, 1, 0},
    {0x6F, (uint8_t[]){0x88}, 1, 0},
    {0xE0, (uint8_t[]){0x04}, 1, 0},
    {0x00, (uint8_t[]){0x0E}, 1, 0},
    {0x02, (uint8_t[]){0xB3}, 1, 0},
    {0x09, (uint8_t[]){0x60}, 1, 0},
    {0x0E, (uint8_t[]){0x48}, 1, 0},
    {0xE0, (uint8_t[]){0x00}, 1, 0},
    {0x11, (uint8_t[]){0x00}, 0, 120},  // SLPOUT
    {0x29, (uint8_t[]){0x00}, 0, 5},  // DSPON
    {0x35, (uint8_t[]){0x00}, 1, 0},
};

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t jd9365_5in_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                     const lcd_touch_pins_t *touch_pins,
                                     esp_lcd_panel_handle_t *out_panel,
                                     esp_lcd_panel_handle_t *out_ctrl,
                                     esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;   // 触摸在 touch_attach 中创建，此处只处理 LCD/触摸共享复位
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

    // 2. DSI 总线（组件预设：2 lane @1500Mbps）
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = JD9365_PANEL_BUS_DSI_2CH_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus), TAG, "新建 DSI 总线失败");

    // 3. DBI 命令接口（发送下面的厂家初始化命令）
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_dbi_io_config_t dbi_config = JD9365_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG, "新建 DBI IO 失败");

    // 4. DPI 视频时序（720x1280 @64MHz ≈ 60Hz，推导见文件头）
    esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = DPI_CLK_FREQ_MHZ,
        .pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565,
        // ⚠️ 必须为 1：本屏走非 direct 的分块刷新，LVGL 只重绘脏区。
        //    num_fbs=2 时 DPI 会在两块帧缓冲间轮换，另一块始终没被完整填过，
        //    扫出来就是未初始化的纯色（实测蓝屏，而 DPI 彩条测试图案正常，
        //    证明链路与像素格式无误，问题只在帧缓冲）。
        .num_fbs = 1,
        .video_timing = {
            .h_size = JD9365_5IN_H_RES,
            .v_size = JD9365_5IN_V_RES,
            // 80MHz 下保持面板标称行时间 12.7us(0x42 SLT)：
            // htotal = 80MHz x 12.7us = 1016 → 水平 porch 合计 1016-720 = 296
            .hsync_pulse_width = 40,
            .hsync_back_porch = 136,
            .hsync_front_porch = 120,
            .vsync_pulse_width = 4,
            .vsync_back_porch = 24,
            .vsync_front_porch = 16,
        },
        .flags.use_dma2d = true,
    };

    // 5. 创建 JD9365 面板（带厂家专用 init_cmds，不用组件内置默认序列）
    jd9365_vendor_config_t vendor_config = {
        .init_cmds = lcd_init_cmds,
        .init_cmds_size = sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]),
        .mipi_config = {
            .dsi_bus = dsi_bus,
            .dpi_config = &dpi_config,
            .lane_num = LCD_MIPI_DSI_LANE_NUM,
        },
    };
    const esp_lcd_panel_dev_config_t lcd_dev_config = {
        .reset_gpio_num = pin_rst,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = LCD_BIT_PER_PIXEL,
        .vendor_config = (void *)&vendor_config,
        .flags = {
            .reset_active_high = 0,
        },
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_jd9365(io, &lcd_dev_config, &panel), TAG, "新建 JD9365 面板失败");
    // GPIO26 同时复位 LCD 和 FT6336U。JD9365 驱动释放复位后已等待
    // 120ms，这里再补 200ms，确保 FT6336U 在后续 I2C 扫描前满足
    // 约 300ms 的上电就绪时间。等待必须放在最后一次共享复位之后；
    // 若放在 esp_lcd_panel_reset() 之前，会被随后的复位脉冲完全抵消。
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "面板复位失败");
    vTaskDelay(pdMS_TO_TICKS(200));
    ESP_LOGI(TAG, "⏳ 共享复位释放后已累计等待 320ms，FT6336U 可开始通信");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "开显示失败");

    // 6. 开背光
    gpio_set_level(pin_bl, 1);

    // JD9365 驱动直接返回底层 DPI 面板句柄，绘制面板即控制面板
    *out_panel = panel;
    if (out_ctrl) {
        *out_ctrl = panel;
    }
    if (out_io) {
        *out_io = io;
    }
    ESP_LOGI(TAG, "✅ JD9365(5in 8862A) MIPI LCD 初始化完成（%dx%d, RGB565）",
             JD9365_5IN_H_RES, JD9365_5IN_V_RES);
    return ESP_OK;
}

// ------------------------------------------------------------------
// FT6336U 触摸（自定义 API，手工挂 LVGL indev）
// ------------------------------------------------------------------
static void jd9365_5in_indev_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    esp_touch_point_t points[1] = {0};
    uint8_t point_num = 0;

    data->state = LV_INDEV_STATE_RELEASED;
    if (!s_touch || esp_touch_ft6336u_read_data(s_touch) != ESP_OK) {
        return;
    }
    if (esp_touch_ft6336u_get_coordinates(s_touch, points, 1, &point_num) && point_num > 0) {
        data->point.x = points[0].x;
        data->point.y = points[0].y;
        data->state = LV_INDEV_STATE_PRESSED;
    }
}

static void jd9365_5in_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                                    uint32_t h_res, uint32_t v_res)
{
    esp_touch_ft6336u_config_t tp_cfg = ESP_TOUCH_FT6336U_CONFIG_DEFAULT();
    tp_cfg.x_max = h_res;
    tp_cfg.y_max = v_res;
    tp_cfg.int_gpio_num = pins->irq;
    // ⚠️ 触摸复位与 LCD 共用 GPIO26：驱动在 rst_gpio_num >= 0 时会打复位脉冲，
    //    面板初始化后再脉冲会把 LCD 一起复位成黑屏——必须传 NC
    //    （共享复位已由 lcd_init 完成）。
    tp_cfg.rst_gpio_num = -1;

    esp_touch_ft6336u_i2c_config_t i2c_cfg = ESP_TOUCH_FT6336U_I2C_CONFIG_DEFAULT();
    i2c_cfg.i2c_num = TP_I2C_PORT;
    i2c_cfg.sda_gpio_num = pins->sda;
    i2c_cfg.scl_gpio_num = pins->scl;
    i2c_cfg.i2c_clk_hz = TP_I2C_HZ;

    // 🔒 只探测已知触摸地址后再初始化。
    //    原因：esp_touch_ft6336u_new 在芯片无应答时仍返回 ESP_OK，且随后会往目标
    //    地址写复位/灵敏度寄存器——若把扫到的未知芯片当触摸用，会写坏它。本板
    //    IO28/29 上还挂着 0x34 = **AXP2101 PMIC**（已只读确认：寄存器 0x03 读出
//    0x4A，正是 AXP2101 的 IC_TYPE；且 10 秒触摸测试中数据完全不变）。它给整板
//    供电，实测按 FT6336 格式写它会立刻 Brownout 断电，务必不要写。
    //    probe 只发地址不写数据，安全。
    int found_addr = -1;
    {
        const i2c_master_bus_config_t probe_bus_cfg = {
            .i2c_port = TP_I2C_PORT,
            .sda_io_num = pins->sda,
            .scl_io_num = pins->scl,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        i2c_master_bus_handle_t probe_bus = NULL;
        if (i2c_new_master_bus(&probe_bus_cfg, &probe_bus) == ESP_OK) {
            for (size_t k = 0; k < sizeof(s_tp_addr_candidates); k++) {
                if (i2c_master_probe(probe_bus, s_tp_addr_candidates[k], 50) == ESP_OK) {
                    found_addr = s_tp_addr_candidates[k];
                    break;
                }
            }
            i2c_del_master_bus(probe_bus);   // 驱动随后会在同一端口自建总线
        }
    }
    if (found_addr < 0) {
        ESP_LOGW(TAG, "⚠️ 触摸无应答(SDA=%d/SCL=%d, 0x38/0x48)，跳过触摸（显示不受影响）",
                 pins->sda, pins->scl);
        return;
    }

    i2c_cfg.device_address = (uint8_t)found_addr;
    esp_err_t ret = esp_touch_ft6336u_new(&i2c_cfg, &tp_cfg, &s_touch);
    if (ret != ESP_OK || !s_touch) {
        ESP_LOGW(TAG, "⚠️ FT6336U 初始化失败（地址 0x%02X）：%s",
                 found_addr, esp_err_to_name(ret));
        s_touch = NULL;
        return;
    }
    // 驱动无应答也返回成功，这里再真读一次确认
    if (esp_touch_ft6336u_read_data(s_touch) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 地址 0x%02X 有应答但读数据失败，放弃触摸", found_addr);
        esp_touch_ft6336u_del(s_touch);
        s_touch = NULL;
        return;
    }
    ESP_LOGI(TAG, "✅ FT6336U 触摸初始化成功（地址 0x%02X）", found_addr);
    esp_touch_ft6336u_set_sensitivity(s_touch, TP_SENSITIVITY);

    // ⚠️ LVGL indev 创建必须在 lvgl_port 锁内（与渲染任务共享 LVGL 状态）
    if (lvgl_port_lock(0)) {
        lv_indev_t *indev = lv_indev_create();
        lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(indev, jd9365_5in_indev_read_cb);
        lv_indev_set_display(indev, disp);
        lvgl_port_unlock();
    }
    ESP_LOGI(TAG, "✅ FT6336U 触摸已挂到 LVGL");
}

// ------------------------------------------------------------------
// 面板描述（竖屏 720x1280）
//
// ⚠️ 不要开 direct_mode + avoid_tearing：实测该组合下 esp_lvgl_port 靠
//    DPI 的 on_refresh_done 回调给信号量，回调不来时 LVGL 任务会握着
//    LVGL 互斥锁卡在 flush，app_main 里随后的 lvgl_port_lock 一并死锁
//    （现象：日志停在 "Starting LVGL task"，屏幕停留在未初始化的蓝屏）。
//    改用分块缓冲 + 内部 RAM DMA，不依赖 VSYNC 回调。
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_jd9365_5in = {
    .name = "JD9365 5in",
    .h_res = JD9365_5IN_H_RES,
    .v_res = JD9365_5IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB565,
    .buffer_px = JD9365_5IN_H_RES * 50,
    .double_buffer = false,
    .buff_dma = true,
    .buff_spiram = false,
    .sw_rotate = true,
    .direct_mode = false,
    .avoid_tearing = false,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = jd9365_5in_lcd_init,
    .touch_attach = jd9365_5in_touch_attach,
};
