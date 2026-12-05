// -*- coding: utf-8 -*-
// JD9365DA-H3 3.49 寸 640x480 MIPI-DSI（海量视界 HL035BVG8899ANT，IPS 常黑，无触摸）。
//
// 本驱动按要求不使用厂家扩展初始化代码（不写 0xE0 扩展页/GIP/Gamma/电源寄存器），
// 仅发送 SLPOUT(0x11) 与 DSPON(0x29)，保留模组出厂 OTP 配置；
// 传入非空最小命令表以防止 esp_lcd_jd9365 在 init_cmds == NULL 时回退执行内置 10.1 寸默认表。
//
// 时序推导（640x480@60Hz 常规参数）：
//   HSA/HBP/HFP = 20/40/70（htotal = 770），VSA/VBP/VFP = 4/12/24（vtotal = 520）；
//   DPI 时钟取 PLL_F240M 整数分频 24MHz（240/10），标称刷新率 = 24MHz / (770 x 520) ≈ 59.94Hz；
//   2-Lane RGB565 有效像素带宽 = 24MHz x 16bpp / 2lane = 192Mbps/lane，公共层 750Mbps 足够。

#include "jd9365da_3_49in_lcd.h"
#include "jd9365da_common.h"
#include "esp_log.h"

static const char *TAG = "jd9365da_3_49in";
#define DPI_CLK_FREQ_MHZ 24

// 最小初始化序列：仅退睡与开显，不覆盖模组出厂 OTP
static const jd9365_lcd_init_cmd_t lcd_init_cmds[] = {
    {0x11, (uint8_t[]){0x00}, 0, 120},  // SLPOUT
    {0x29, (uint8_t[]){0x00}, 0, 20},   // DSPON
};

static esp_err_t jd9365da_3_49in_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                          const lcd_touch_pins_t *touch_pins,
                                          esp_lcd_panel_handle_t *out_panel,
                                          esp_lcd_panel_handle_t *out_ctrl,
                                          esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;
    esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = DPI_CLK_FREQ_MHZ,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
        .num_fbs = 2,
        .video_timing = {
            .h_size = JD9365DA_3_49IN_H_RES,
            .v_size = JD9365DA_3_49IN_V_RES,
            .hsync_pulse_width = 20,
            .hsync_back_porch = 40,
            .hsync_front_porch = 70,
            .vsync_pulse_width = 4,
            .vsync_back_porch = 12,
            .vsync_front_porch = 24,
        },
    };
    const esp_err_t ret = jd9365da_panel_init(&dpi_config, lcd_init_cmds,
        sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]),
        pin_rst, pin_bl, out_panel, out_ctrl, out_io);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "✅ JD9365DA(3.49in HL035BVG8899ANT) MIPI LCD 初始化完成（%dx%d, RGB565, DPI %dMHz≈59.9Hz, 最小初始化）",
                 JD9365DA_3_49IN_H_RES, JD9365DA_3_49IN_V_RES, DPI_CLK_FREQ_MHZ);
    }
    return ret;
}

const lcd_panel_desc_t lcd_panel_jd9365da_3_49in = {
    .name = "JD9365DA 3.49in",
    .h_res = JD9365DA_3_49IN_H_RES,
    .v_res = JD9365DA_3_49IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB565,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = jd9365da_3_49in_lcd_init,
    .touch_attach = NULL,
};
