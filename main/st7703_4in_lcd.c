// -*- coding: utf-8 -*-
// ST7703 720x720 MIPI-DSI 屏（4 寸）+ GT911 触摸，自包含为一份 lcd_panel_desc_t。
// 面板时序/DSI 参数移植自 E:\ESP32P4\esp32p4_4in_st7703_mipi，原样保留。

#include "st7703_4in_lcd.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st7703.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"

#include "lcd_panel.h"

static const char *TAG = "st7703_lcd";

// ============ 面板/ MIPI DSI 参数（与参考工程一致）============
#define LCD_BIT_PER_PIXEL               16
#define LCD_MIPI_DSI_LANE_NUM           2
#define LCD_MIPI_DSI_LANE_RATE_MBPS     480
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3      // DSI PHY 由内部 LDO 通道 3 供电
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500
#define DPI_CLK_FREQ_MHZ                46

// ============ 触摸 I2C 参数 ============
#define TP_I2C_PORT  I2C_NUM_0
#define TP_I2C_HZ    400000

static esp_ldo_channel_handle_t s_phy_ldo = NULL;

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t st7703_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                 const lcd_touch_pins_t *touch_pins,
                                 esp_lcd_panel_handle_t *out_panel,
                                 esp_lcd_panel_handle_t *out_ctrl,
                                 esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;
    ESP_RETURN_ON_FALSE(out_panel, ESP_ERR_INVALID_ARG, TAG, "out_panel 为空");

    // 0. 背光脚配置为输出，先关掉（面板初始化完再开，避免花屏）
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

    // 2. 新建 MIPI DSI 总线
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = LCD_MIPI_DSI_LANE_NUM,
        // 0 = 让驱动按芯片版本选 PHY PLL 参考时钟：P4 v1.x 用 PLL_F20M，P4X(v3.x) 用 XTAL。
        // 旧宏 MIPI_DSI_PHY_CLK_SRC_DEFAULT 固定为 PLL_F20M，在 v3.x 上会在 esp_lcd_new_dsi_bus 里 abort()。
        .phy_clk_src = 0,
        .lane_bit_rate_mbps = LCD_MIPI_DSI_LANE_RATE_MBPS,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus), TAG, "新建 DSI 总线失败");

    // 3. DBI 命令接口（用于发送 ST7703 初始化命令）
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_dbi_io_config_t dbi_config = ST7703_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG, "新建 DBI IO 失败");

    // 4. DPI 视频时序
    esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = DPI_CLK_FREQ_MHZ,
        .pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565,
        .num_fbs = 2,
        .video_timing = {
            .h_size = ST7703_LCD_H_RES,
            .v_size = ST7703_LCD_V_RES,
            .hsync_pulse_width = 20,
            .hsync_back_porch = 80,
            .hsync_front_porch = 80,
            .vsync_pulse_width = 4,
            .vsync_back_porch = 12,
            .vsync_front_porch = 30,
        },
        .flags = { .use_dma2d = true },
    };

    // 5. 创建 ST7703 面板
    st7703_vendor_config_t vendor_config = {
        .mipi_config = {
            .dsi_bus = dsi_bus,
            .dpi_config = &dpi_config,
        },
        .flags = { .use_mipi_interface = 1 },
    };
    const esp_lcd_panel_dev_config_t lcd_dev_config = {
        .reset_gpio_num = pin_rst,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = LCD_BIT_PER_PIXEL,
        .vendor_config = (void *)&vendor_config,
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7703(io, &lcd_dev_config, &panel), TAG, "新建 ST7703 面板失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "面板复位失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "开显示失败");

    // 6. 开背光
    gpio_set_level(pin_bl, 1);

    // ST7703 无独立 vendor 包装，绘制面板即控制面板
    *out_panel = panel;
    if (out_ctrl) {
        *out_ctrl = panel;
    }
    if (out_io) {
        *out_io = io;
    }
    ESP_LOGI(TAG, "✅ ST7703 MIPI LCD 初始化完成（%dx%d, RGB565）", ST7703_LCD_H_RES, ST7703_LCD_V_RES);
    return ESP_OK;
}

// ------------------------------------------------------------------
// GT911 触摸（标准 esp_lcd_touch，走 lvgl_port_add_touch）
// ------------------------------------------------------------------
static esp_lcd_touch_handle_t gt911_init(const lcd_touch_pins_t *pins,
                                         uint32_t h_res, uint32_t v_res)
{
    i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = TP_I2C_PORT,
        .sda_io_num = pins->sda,
        .scl_io_num = pins->scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags = { .enable_internal_pullup = 1 },
    };
    i2c_master_bus_handle_t bus = NULL;
    if (i2c_new_master_bus(&i2c_cfg, &bus) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 触摸 I2C 总线创建失败");
        return NULL;
    }

    esp_lcd_panel_io_handle_t tp_io = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_cfg = {
        .dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS,
        .control_phase_bytes = 1,
        .dc_bit_offset = 0,
        .lcd_cmd_bits = 16,
        .lcd_param_bits = 0,
        .flags = { .disable_control_phase = 1 },
        .scl_speed_hz = TP_I2C_HZ,
    };
    if (esp_lcd_new_panel_io_i2c(bus, &tp_io_cfg, &tp_io) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 触摸 I2C panel IO 创建失败");
        return NULL;
    }

    esp_lcd_touch_config_t tcfg = {
        .x_max = h_res,
        .y_max = v_res,
        // ⚠️ 触摸复位与 LCD 共用 GPIO26，GT911 驱动会对 rst 打复位脉冲；
        //    面板初始化后再脉冲会把 LCD 复位成黑屏——必须传 NC（共享复位
        //    已由 lcd_init 完成）。
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = pins->irq,
        .levels = { .reset = 0, .interrupt = 0 },
        .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },
    };
    esp_lcd_touch_handle_t touch = NULL;
    if (esp_lcd_touch_new_i2c_gt911(tp_io, &tcfg, &touch) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ GT911 初始化失败（检查 TP_SCL=%d/TP_SDA=%d/TP_INT=%d 及地址）",
                 pins->scl, pins->sda, pins->irq);
        return NULL;
    }
    ESP_LOGI(TAG, "✅ GT911 触摸初始化成功");
    return touch;
}

static void st7703_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                                uint32_t h_res, uint32_t v_res)
{
    esp_lcd_touch_handle_t touch = gt911_init(pins, h_res, v_res);
    if (!touch) {
        return;
    }
    const lvgl_port_touch_cfg_t touch_cfg = {
        .disp = disp,
        .handle = touch,
    };
    if (lvgl_port_add_touch(&touch_cfg) == NULL) {
        ESP_LOGW(TAG, "⚠️ 触摸注册到 LVGL 失败");
    } else {
        ESP_LOGI(TAG, "✅ 触摸已注册到 LVGL");
    }
}

// ------------------------------------------------------------------
// 面板描述
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_st7703_4in = {
    .name = "ST7703 4in",
    .h_res = ST7703_LCD_H_RES,
    .v_res = ST7703_LCD_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB565,
    .buffer_px = ST7703_LCD_H_RES * 50,
    .double_buffer = false,
    .buff_dma = true,
    .buff_spiram = false,
    .sw_rotate = true,
    .direct_mode = false,
    .avoid_tearing = false,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = st7703_lcd_init,
    .touch_attach = st7703_touch_attach,
};
