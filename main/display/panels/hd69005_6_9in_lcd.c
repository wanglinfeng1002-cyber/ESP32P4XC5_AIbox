// -*- coding: utf-8 -*-
#include "hd69005_6_9in_lcd.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st7703.h"
#include "esp_ldo_regulator.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lcd_panel.h"
#include "lcd_touch_gt911.h"

#ifndef HD69005_6_9IN_USE_VENDOR_INIT
#define HD69005_6_9IN_USE_VENDOR_INIT 1
#endif
#ifndef HD69005_6_9IN_DSI_READBACK
#define HD69005_6_9IN_DSI_READBACK 0
#endif
#ifndef HD69005_6_9IN_TEST_PATTERN
#define HD69005_6_9IN_TEST_PATTERN 1
#endif
#ifndef HD69005_6_9IN_ALL_PIXEL_ON
#define HD69005_6_9IN_ALL_PIXEL_ON 0
#endif
#ifndef HD69005_6_9IN_TOUCH_MIRROR_X
#define HD69005_6_9IN_TOUCH_MIRROR_X 0
#endif
#ifndef HD69005_6_9IN_TOUCH_MIRROR_Y
#define HD69005_6_9IN_TOUCH_MIRROR_Y 0
#endif

#if HD69005_6_9IN_DSI_READBACK || !HD69005_6_9IN_USE_VENDOR_INIT
#include <stdio.h>
#endif

#if HD69005_6_9IN_DSI_READBACK

// ESP-IDF 6.1 的 DBI 读取会切换 DSI Host 模式；升级时复核 MODE_CFG 的恢复逻辑。
#include "hal/mipi_dsi_hal.h"
#include "soc/mipi_dsi_host_reg.h"
#include "soc/soc.h"
#endif

#define LCD_BIT_PER_PIXEL              16
#define HD69005_6_9IN_DPI_CLK_MHZ       60
#define HD69005_6_9IN_LANE_RATE_MBPS    750
#define HD69005_6_9IN_HSA               30
#define HD69005_6_9IN_HBP               60
#define HD69005_6_9IN_HFP               40
#define HD69005_6_9IN_VSA               3
#define HD69005_6_9IN_VBP               15
#define HD69005_6_9IN_VFP               15

static const char *TAG = "hd69005_6_9in";
static esp_ldo_channel_handle_t s_phy_ldo;

// 实机仅在 F1 12 87 后可读到 FL7707 系列扩展寄存器；厂家表中的旧 ST7703 密码 83 不生效。
static const uint8_t hd69005_unlock[] = {0xF1, 0x12, 0x87};
#if HD69005_6_9IN_USE_VENDOR_INIT
// 厂家 BA 首字节为 0x33（四通道），改为 ESP32-P4 的双通道 0x31。
static const uint8_t hd69005_dsi_2lane[] = {
    0x31, 0x81, 0x05, 0xF9, 0x0E, 0x0E, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x44, 0x25, 0x00, 0x90, 0x0A, 0x00, 0x00, 0x01, 0x4F, 0x01, 0x00, 0x00, 0x37,
};

// 厂家 QV069HDU-N80-2QP0 正扫 2power V4.3 命令表。
static const st7703_lcd_init_cmd_t hd69005_6_9in_init_cmds[] = {
    {0xB9, hd69005_unlock, sizeof(hd69005_unlock), 0},
    // FL7707 SETDISP：NL=0x164，扫描 1424 行；RESO_SEL=5，扫描 600 RGB 列。
    {0xB2, (uint8_t[]){0x64, 0x05, 0x78}, 3, 0},
    {0xB3, (uint8_t[]){0x10, 0x10, 0x28, 0x28, 0x03, 0xFF, 0x00, 0x00, 0x00, 0x00}, 10, 0},
    {0xB4, (uint8_t[]){0x80}, 1, 0},
    {0xB5, (uint8_t[]){0x0D, 0x0D}, 2, 0},
    {0xB6, (uint8_t[]){0x4E, 0x4E}, 2, 0},
    {0xB8, (uint8_t[]){0x26, 0x22, 0xF0, 0x63}, 4, 0},
    {0xBA, hd69005_dsi_2lane, sizeof(hd69005_dsi_2lane), 0},
    {0xBC, (uint8_t[]){0x47}, 1, 0},
    {0xBF, (uint8_t[]){0x02, 0x11, 0x00}, 3, 0},
    {0xC0, (uint8_t[]){0x73, 0x73, 0x50, 0x50, 0x00, 0x00, 0x12, 0x70, 0x00}, 9, 0},
    {0xC1, (uint8_t[]){0x53, 0x00, 0x32, 0x32, 0x99, 0xE4, 0xFF, 0xFF, 0xCC, 0xCC, 0x77, 0x77}, 12, 0},
    {0xC7, (uint8_t[]){0xB8, 0x00, 0x0A, 0x00, 0x00, 0x02}, 6, 0},
    {0xC8, (uint8_t[]){0x10, 0x40, 0x1E, 0x02}, 4, 0},
    {0xCC, (uint8_t[]){0x0B}, 1, 0},
    {0xE0, (uint8_t[]){0x00, 0x0A, 0x11, 0x2B, 0x3B, 0x3F, 0x44, 0x3B, 0x07, 0x0D, 0x0E, 0x12,
                       0x12, 0x11, 0x13, 0x11, 0x17, 0x00, 0x0A, 0x11, 0x2B, 0x3B, 0x3F, 0x44,
                       0x3B, 0x07, 0x0D, 0x0E, 0x12, 0x12, 0x11, 0x13, 0x11, 0x17}, 34, 0},
    {0xE3, (uint8_t[]){0x07, 0x07, 0x0B, 0x0B, 0x0B, 0x0B, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x80, 0xC0, 0x10}, 14, 0},
    {0xE9, (uint8_t[]){0xC8, 0x10, 0x0A, 0x10, 0x0D, 0x80, 0x38, 0x12, 0x31, 0x23, 0x4F, 0x86, 0x80, 0x38,
                       0x47, 0x08, 0x00, 0x00, 0x4F, 0x00, 0x00, 0x04, 0x00, 0x00, 0x4F, 0x00, 0x00, 0x04,
                       0x94, 0xA3, 0xF8, 0x18, 0x13, 0x57, 0x88, 0x88, 0x88, 0x88, 0x88,
                       0x94, 0xA2, 0xF8, 0x08, 0x02, 0x46, 0x88, 0x88, 0x88, 0x88, 0x88,
                       0x00, 0x00, 0x00, 0x01, 0x00, 0x80, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 63, 0},
    {0xEA, (uint8_t[]){0x00, 0x1A, 0x00, 0x00, 0x00, 0x00, 0x01, 0x0A, 0x41, 0x01, 0x02, 0x00,
                       0x94, 0xA0, 0x8F, 0x28, 0x64, 0x20, 0x88, 0x88, 0x88, 0x88, 0x88,
                       0x94, 0xA1, 0x8F, 0x38, 0x75, 0x31, 0x88, 0x88, 0x88, 0x88, 0x88,
                       0x23, 0x10, 0x00, 0x01, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                       0x00, 0x00, 0x05, 0xAA, 0x00, 0x00, 0x40, 0x80, 0x38, 0x40, 0x80, 0x38, 0x00}, 61, 0},
    {0xEF, (uint8_t[]){0xFF, 0xFF, 0x01}, 3, 0},
    {0x11, NULL, 0, 150},
    // 同族屏曾在退出睡眠后回载四通道 OTP 值，开显示前补写双通道配置。
    {0xB9, hd69005_unlock, sizeof(hd69005_unlock), 0},
    {0xBA, hd69005_dsi_2lane, sizeof(hd69005_dsi_2lane), 10},
    {0x29, NULL, 0, 50},
};

#else
static uint8_t s_otp_ba0;
static const st7703_lcd_init_cmd_t hd69005_otp_2lane_cmds[] = {
    {0xB9, hd69005_unlock, sizeof(hd69005_unlock), 0},
    {0xBA, &s_otp_ba0, 1, 10},
    {0x29, NULL, 0, 50},
};
#endif

#if HD69005_6_9IN_DSI_READBACK || !HD69005_6_9IN_USE_VENDOR_INIT
static esp_err_t hd69005_read_reg(esp_lcd_panel_io_handle_t io, const char *phase,
                                 uint8_t reg, uint8_t *data, size_t len)
{
    const esp_err_t ret = esp_lcd_panel_io_rx_param(io, reg, data, len);
    if (ret == ESP_OK) {
        char hex[3 * 8 + 1] = {0};
        size_t pos = 0;
        for (size_t i = 0; i < len; i++) {
            const int n = snprintf(hex + pos, sizeof(hex) - pos, "%s%02X", i ? " " : "", data[i]);
            if (n < 0 || (size_t)n >= sizeof(hex) - pos) {
                break;
            }
            pos += (size_t)n;
        }
        ESP_LOGI(TAG, "%s：0x%02X = %s", phase, reg, hex);
    } else {
        ESP_LOGW(TAG, "%s：0x%02X 读取失败：%s", phase, reg, esp_err_to_name(ret));
    }
    return ret;
}

static void hd69005_probe_reg(esp_lcd_panel_io_handle_t io, const char *phase, uint8_t reg, size_t len)
{
    uint8_t data[8] = {0};
    (void)hd69005_read_reg(io, phase, reg, data, len);
}
#endif

#if !HD69005_6_9IN_USE_VENDOR_INIT
static esp_err_t hd69005_probe_otp_after_sleep_out(esp_lcd_panel_io_handle_t io)
{
    hd69005_probe_reg(io, "复位后", 0x04, 3);
    hd69005_probe_reg(io, "复位后", 0x0A, 1);
    hd69005_probe_reg(io, "复位后", 0x0C, 1);
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0x11, NULL, 0), TAG, "退出睡眠失败");
    vTaskDelay(pdMS_TO_TICKS(150));
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0xB9, hd69005_unlock, sizeof(hd69005_unlock)),
                        TAG, "退睡后解锁失败");
    static const uint8_t regs[][2] = {
        {0x0A, 1}, {0x09, 4}, {0xB2, 3}, {0xB6, 2}, {0xB8, 4}, {0xBA, 4},
        {0xC1, 4}, {0xC6, 4}, {0xC7, 4}, {0xCC, 1}, {0xE9, 4}, {0xEA, 4},
    };
    uint8_t ba_otp[4] = {0};
    for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
        if (regs[i][0] == 0xBA) {
            ESP_RETURN_ON_ERROR(hd69005_read_reg(io, "退睡后OTP", 0xBA, ba_otp, sizeof(ba_otp)),
                                TAG, "无法读取原始通道配置，停止改写");
            ESP_RETURN_ON_FALSE(ba_otp[0] || ba_otp[1] || ba_otp[2] || ba_otp[3],
                                ESP_ERR_INVALID_RESPONSE, TAG, "通道寄存器全零，停止改写");
        } else {
            hd69005_probe_reg(io, "退睡后OTP", regs[i][0], regs[i][1]);
        }
    }
    s_otp_ba0 = (ba_otp[0] & 0xFC) | 0x01;
    ESP_LOGI(TAG, "保留退睡后参数，仅将 0xBA[0] 从 0x%02X 切为 0x%02X（双通道）", ba_otp[0], s_otp_ba0);
    return ESP_OK;
}
#endif

#if HD69005_6_9IN_DSI_READBACK
static void hd69005_probe_vendor_regs(esp_lcd_panel_io_handle_t io, const char *phase)
{
    hd69005_probe_reg(io, phase, 0xB2, 3);
    hd69005_probe_reg(io, phase, 0xB6, 2);
    hd69005_probe_reg(io, phase, 0xBA, 4);
    hd69005_probe_reg(io, phase, 0xCC, 1);
}

#if HD69005_6_9IN_USE_VENDOR_INIT
static void hd69005_probe_before_init(esp_lcd_panel_io_handle_t io)
{
    hd69005_probe_reg(io, "复位后", 0x04, 3);
    hd69005_probe_reg(io, "复位后", 0x0A, 1);
    hd69005_probe_reg(io, "复位后", 0x0C, 1);
    const esp_err_t ret = esp_lcd_panel_io_tx_param(io, 0xB9, hd69005_unlock, sizeof(hd69005_unlock));
    if (ret == ESP_OK) {
        hd69005_probe_reg(io, "解锁后默认值", 0xB2, 3);
        hd69005_probe_reg(io, "解锁后默认值", 0xBA, 4);
    } else {
        ESP_LOGW(TAG, "诊断解锁失败：%s", esp_err_to_name(ret));
    }
    const uint8_t lock[] = {0, 0, 0};
    const esp_err_t lock_ret = esp_lcd_panel_io_tx_param(io, 0xB9, lock, sizeof(lock));
    if (lock_ret != ESP_OK) {
        ESP_LOGW(TAG, "恢复扩展命令锁定失败：%s", esp_err_to_name(lock_ret));
    }
}

#endif

static void hd69005_readback(esp_lcd_panel_io_handle_t io)
{
    const uint32_t mode = REG_GET_FIELD(DSI_HOST_MODE_CFG_REG, DSI_HOST_CMD_VIDEO_MODE);
    const char *phase = "初始化后";
    hd69005_probe_reg(io, phase, 0x0A, 1);
    hd69005_probe_reg(io, phase, 0x0C, 1);
    hd69005_probe_reg(io, phase, 0x0D, 1);
    hd69005_probe_vendor_regs(io, phase);
    hd69005_probe_reg(io, phase, 0x09, 4);
    hd69005_probe_reg(io, phase, 0xE9, 4);
    REG_SET_FIELD(DSI_HOST_MODE_CFG_REG, DSI_HOST_CMD_VIDEO_MODE, mode);
    ESP_LOGI(TAG, "DSI 主机状态：INT_ST0=0x%08lX，INT_ST1=0x%08lX",
             (unsigned long)REG_READ(DSI_HOST_INT_ST0_REG),
             (unsigned long)REG_READ(DSI_HOST_INT_ST1_REG));
}
#endif

static esp_err_t hd69005_6_9in_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                     const lcd_touch_pins_t *touch_pins,
                                     esp_lcd_panel_handle_t *out_panel,
                                     esp_lcd_panel_handle_t *out_ctrl,
                                     esp_lcd_panel_io_handle_t *out_io)
{
    ESP_RETURN_ON_FALSE(out_panel && GPIO_IS_VALID_OUTPUT_GPIO(pin_rst) &&
                        GPIO_IS_VALID_OUTPUT_GPIO(pin_bl) && pin_rst != pin_bl,
                        ESP_ERR_INVALID_ARG, TAG, "面板输出或 GPIO 参数无效");
    ESP_RETURN_ON_FALSE(!s_phy_ldo, ESP_ERR_INVALID_STATE, TAG, "面板已初始化");
    *out_panel = NULL;
    if (out_ctrl) *out_ctrl = NULL;
    if (out_io) *out_io = NULL;

    const bool strap_tp_irq = touch_pins && touch_pins->rst == pin_rst &&
                              GPIO_IS_VALID_OUTPUT_GPIO(touch_pins->irq) &&
                              touch_pins->irq != pin_rst && touch_pins->irq != pin_bl;
    const gpio_config_t outputs = {
        .pin_bit_mask = (1ULL << pin_rst) | (1ULL << pin_bl),
        .mode = GPIO_MODE_OUTPUT,
    };
    const gpio_config_t irq_input = {
        .pin_bit_mask = strap_tp_irq ? (1ULL << touch_pins->irq) : 0,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
    };
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;
    esp_err_t ret;

    ESP_GOTO_ON_ERROR(gpio_config(&outputs), fail, TAG, "配置复位与背光 GPIO 失败");
    ESP_GOTO_ON_ERROR(gpio_set_level(pin_bl, 0), fail, TAG, "关闭背光失败");
    ESP_GOTO_ON_ERROR(gpio_set_level(pin_rst, 0), fail, TAG, "拉低共享复位失败");
    if (strap_tp_irq) {
        // GT9110 在共享 RESET 上升沿采样 INT，低电平选择 7 位地址 0x5D。
        ESP_GOTO_ON_ERROR(gpio_set_pull_mode(touch_pins->irq, GPIO_FLOATING), fail, TAG, "关闭触摸 INT 上下拉失败");
        ESP_GOTO_ON_ERROR(gpio_set_level(touch_pins->irq, 0), fail, TAG, "设置触摸选址电平失败");
        ESP_GOTO_ON_ERROR(gpio_set_direction(touch_pins->irq, GPIO_MODE_OUTPUT), fail, TAG, "配置触摸选址输出失败");
    }
    const esp_ldo_channel_config_t ldo_cfg = {.chan_id = 3, .voltage_mv = 2500};
    ESP_GOTO_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &s_phy_ldo), fail, TAG, "申请 DSI PHY 电源失败");
    esp_lcd_dsi_bus_config_t bus_cfg = ST7703_PANEL_BUS_DSI_2CH_CONFIG();
    bus_cfg.lane_bit_rate_mbps = HD69005_6_9IN_LANE_RATE_MBPS;
    ESP_GOTO_ON_ERROR(esp_lcd_new_dsi_bus(&bus_cfg, &dsi_bus), fail, TAG, "创建 DSI 总线失败");
    const esp_lcd_dbi_io_config_t io_cfg = ST7703_PANEL_IO_DBI_CONFIG();
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &io_cfg, &io), fail, TAG, "创建 DBI 命令接口失败");

    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_GOTO_ON_ERROR(gpio_set_level(pin_rst, 1), fail, TAG, "释放共享复位失败");
    vTaskDelay(pdMS_TO_TICKS(10));
    if (strap_tp_irq) {
        ESP_GOTO_ON_ERROR(gpio_config(&irq_input), fail, TAG, "恢复触摸 INT 浮空输入失败");
    }
    vTaskDelay(pdMS_TO_TICKS(110));

    const esp_lcd_dpi_panel_config_t dpi_cfg = {
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = HD69005_6_9IN_DPI_CLK_MHZ,
        .virtual_channel = 0,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
        .num_fbs = 3,
        .video_timing = {
            .h_size = HD69005_6_9IN_DPI_H_RES,
            .v_size = HD69005_6_9IN_V_RES,
            .hsync_pulse_width = HD69005_6_9IN_HSA,
            .hsync_back_porch = HD69005_6_9IN_HBP,
            .hsync_front_porch = HD69005_6_9IN_HFP,
            .vsync_pulse_width = HD69005_6_9IN_VSA,
            .vsync_back_porch = HD69005_6_9IN_VBP,
            .vsync_front_porch = HD69005_6_9IN_VFP,
        },
    };
#if !HD69005_6_9IN_USE_VENDOR_INIT
    ESP_GOTO_ON_ERROR(hd69005_probe_otp_after_sleep_out(io), fail, TAG, "退睡探测失败");
#endif
    st7703_vendor_config_t vendor_cfg = {
#if HD69005_6_9IN_USE_VENDOR_INIT
        .init_cmds = hd69005_6_9in_init_cmds,
        .init_cmds_size = sizeof(hd69005_6_9in_init_cmds) / sizeof(hd69005_6_9in_init_cmds[0]),
#else
        .init_cmds = hd69005_otp_2lane_cmds,
        .init_cmds_size = sizeof(hd69005_otp_2lane_cmds) / sizeof(hd69005_otp_2lane_cmds[0]),
#endif
        .mipi_config = {.dsi_bus = dsi_bus, .dpi_config = &dpi_cfg},
        .flags = {.use_mipi_interface = 1},
    };
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = GPIO_NUM_NC, // 已手动协调共享复位，不再发送软件复位。
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = LCD_BIT_PER_PIXEL,
        .vendor_config = &vendor_cfg,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_st7703(io, &panel_cfg, &panel), fail, TAG, "创建华迪创显面板失败");
#if HD69005_6_9IN_DSI_READBACK && HD69005_6_9IN_USE_VENDOR_INIT
    hd69005_probe_before_init(io);
#endif
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(panel), fail, TAG, "初始化华迪创显面板失败");
#if HD69005_6_9IN_DSI_READBACK
    hd69005_readback(io);
#endif
    ESP_GOTO_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), fail, TAG, "开启显示失败");
#if HD69005_6_9IN_TEST_PATTERN
    ESP_GOTO_ON_ERROR(esp_lcd_dpi_panel_set_pattern(panel, MIPI_DSI_PATTERN_BAR_VERTICAL), fail, TAG, "开启 DSI 硬件彩条失败");
    ESP_LOGI(TAG, "已开启覆盖 %d 列的 DSI 硬件竖彩条", HD69005_6_9IN_DPI_H_RES);
#endif
#if HD69005_6_9IN_ALL_PIXEL_ON
    ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0x23, NULL, 0), fail, TAG, "发送全像素点亮命令失败");
#endif
    ESP_GOTO_ON_ERROR(gpio_set_level(pin_bl, 1), fail, TAG, "开启背光失败");
    *out_panel = panel;
    if (out_ctrl) *out_ctrl = panel;
    if (out_io) *out_io = io;
    ESP_LOGI(TAG, "华迪创显 HD69005C30-V1 初始化完成：%dx%d，RGB565，双通道 %d Mbps，DPI %d MHz",
             HD69005_6_9IN_H_RES, HD69005_6_9IN_V_RES,
             HD69005_6_9IN_LANE_RATE_MBPS, HD69005_6_9IN_DPI_CLK_MHZ);
    return ESP_OK;

fail:
    if (strap_tp_irq) (void)gpio_config(&irq_input);
    if (panel) (void)esp_lcd_panel_del(panel);
    if (io) (void)esp_lcd_panel_io_del(io);
    if (dsi_bus) (void)esp_lcd_del_dsi_bus(dsi_bus);
    if (s_phy_ldo) {
        (void)esp_ldo_release_channel(s_phy_ldo);
        s_phy_ldo = NULL;
    }
    return ret;
}

static void hd69005_6_9in_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                                      uint32_t h_res, uint32_t v_res)
{
    lcd_touch_gt911_attach_ex(disp, pins, h_res, v_res,
                             HD69005_6_9IN_TOUCH_MIRROR_X, HD69005_6_9IN_TOUCH_MIRROR_Y);
}

const lcd_panel_desc_t lcd_panel_hd69005_6_9in = {
    .video_id = "hd69005_6_9in",
    .name = "HD69005 6.9in",
    .h_res = HD69005_6_9IN_H_RES,
    .v_res = HD69005_6_9IN_V_RES,
    .dpi_h_res = HD69005_6_9IN_DPI_H_RES,
    .dpi_x_offset = HD69005_6_9IN_DPI_X_OFFSET,
    .color_format = LV_COLOR_FORMAT_RGB565,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = hd69005_6_9in_lcd_init,
    .touch_attach = hd69005_6_9in_touch_attach,
};
