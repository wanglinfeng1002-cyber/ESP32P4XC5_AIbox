// -*- coding: utf-8 -*-
// JD9365 5 寸 720x1280 MIPI-DSI（8862A 模组，本批次无触摸），自包含为一份 lcd_panel_desc_t。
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

// ⛔ 本批次不接触摸：模组虽标称 FT6336U（面板脚 25-30 为 TP_INT/SDA/SCL/RESET/
//    TP_VCI），但实测 IO28/29 总线上 0x08~0x77 全段只有 0x34（AXP2101 PMIC，
//    读寄存器 0x03=0x4A 已确认）应答，FT6336U 始终无响应。已排除：地址（全段扫
//    描）、SDA/SCL 反接、复位时序（手册 Tpon/Trsi 要求 ≥300ms，实测等到 11 秒仍
//    无应答）、其它引脚组合。判定为硬件侧（TP_VCI 供电 / TP_RESET 电平 / 触摸层
//    贴合），交由厂家处理，故此处不接触摸。
//    ⚠️ 若日后补上触摸：0x34 是给整板供电的 PMIC，任何探测都不得对它写寄存器
//    （曾因误把它当触摸写寄存器导致 Brownout 开机即关机）。

#include "jd9365_5in_lcd.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_jd9365.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "lvgl.h"

#include "lcd_panel.h"

static const char *TAG = "jd9365_5in";

// ============ MIPI DSI / DPI 参数 ============
#define LCD_BIT_PER_PIXEL               16
#define LCD_MIPI_DSI_LANE_NUM           2
// 📝 实测记录（勿把下面当成已证实的因果）：本屏在 64MHz + 水平 porch
//    20/20/40（htotal 800）时整屏深蓝不出画；改成 80MHz + porch 40/136/120
//    （htotal 1016，对齐面板标称行时间 12.7us）后立即正常。**两个变量是一起
//    改的**，究竟是频率还是行时间起作用未单独验证过。
//    参考：DPI 默认源是 PLL_F240M，IDF 按 roundf(源/期望) 取整分频后再按取整
//    后的实际频率配置，所以非整数分频只是频率有偏差、并不必然不出画
//    （本仓库 st7703_4in 用 46MHz、240/46≈5.22 非整数，工作正常）。
#define DPI_CLK_FREQ_MHZ                80
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

static esp_ldo_channel_handle_t s_phy_ldo = NULL;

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
    (void)touch_pins;   // 本批次模组无触摸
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
        // 📝 排查蓝屏时从 2 改成 1，但改完仍然蓝屏——真正解决问题的是后面的
        //    DPI 时钟/porch 调整，**这里改 1 并非必需**。保持 1 只是因为本屏
        //    走非 direct 的分块刷新、单缓冲已够用。
        //    （本仓库 st7703_4in / axs15260_6_2in / fl7703_4in / gx610_12in
        //      同样是非 direct 模式但用 num_fbs=2，均工作正常。）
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
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "面板复位失败");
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
    .touch_attach = NULL,
};
