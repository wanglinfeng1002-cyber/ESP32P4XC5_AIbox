// -*- coding: utf-8 -*-
// JD9366 10.1 寸 800x1280 MIPI-DSI 竖屏 + JD9366T BackDoor 触摸。
// 显示时序与初始化序列来自 E:\ESP32P4\ESP32P4-10.1IN-JD9366 的 main 分支。

#include "jd9366_10_1in_lcd.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_lcd_jd9366.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_jd9366.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"

#include "lcd_panel.h"

static const char *TAG = "jd9366_10_1in";

#define LCD_BITS_PER_PIXEL              16
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500
#define JD9366_TOUCH_I2C_PORT            I2C_NUM_1
#define JD9366_TOUCH_I2C_FREQ_HZ         400000

static esp_ldo_channel_handle_t s_phy_ldo = NULL;
static i2c_master_bus_handle_t s_touch_bus = NULL;
static esp_lcd_panel_io_handle_t s_touch_io = NULL;
static esp_lcd_touch_handle_t s_touch = NULL;

static esp_err_t jd9366_touch_prepare(const lcd_touch_pins_t *pins,
                                      uint32_t h_res, uint32_t v_res)
{
    ESP_RETURN_ON_FALSE(pins, ESP_ERR_INVALID_ARG, TAG, "触摸引脚配置为空");
    if (s_touch != NULL) {
        return ESP_OK;
    }

    const i2c_master_bus_config_t bus_config = {
        .i2c_port = JD9366_TOUCH_I2C_PORT,
        .sda_io_num = pins->sda,
        .scl_io_num = pins->scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags = { .enable_internal_pullup = 1 },
    };
    esp_err_t ret = i2c_new_master_bus(&bus_config, &s_touch_bus);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 创建 JD9366T 触摸 I2C1 总线失败：%s", esp_err_to_name(ret));
        return ret;
    }

    esp_lcd_panel_io_i2c_config_t io_config = ESP_LCD_TOUCH_IO_I2C_JD9366_CONFIG();
    io_config.scl_speed_hz = JD9366_TOUCH_I2C_FREQ_HZ;
    ret = esp_lcd_new_panel_io_i2c(s_touch_bus, &io_config, &s_touch_io);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 创建 JD9366T 触摸 panel IO 失败：%s", esp_err_to_name(ret));
        i2c_del_master_bus(s_touch_bus);
        s_touch_bus = NULL;
        return ret;
    }

    const esp_lcd_touch_config_t touch_config = {
        .x_max = h_res,
        .y_max = v_res,
        // AIbox 的 LCD_RST 与 TP_RST 共用 GPIO26。LCD 已完成统一复位，
        // 此处必须传 NC，避免屏幕点亮后再次复位为黑屏。
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = pins->irq,
        .levels = { .reset = 0, .interrupt = 0 },
        .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },
    };
    ret = esp_lcd_touch_new_i2c_jd9366(s_touch_io, &touch_config, &s_touch);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ JD9366T 触摸初始化失败：%s", esp_err_to_name(ret));
        esp_lcd_panel_io_del(s_touch_io);
        s_touch_io = NULL;
        i2c_del_master_bus(s_touch_bus);
        s_touch_bus = NULL;
        return ret;
    }

    ESP_LOGI(TAG,
             "✅ JD9366T 触摸已连接：I2C1 SDA=IO%d SCL=IO%d INT=IO%d，地址=0x%02X",
             pins->sda, pins->scl, pins->irq,
             ESP_LCD_TOUCH_IO_I2C_JD9366_ADDRESS);
    return ESP_OK;
}

static void jd9366_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                                uint32_t h_res, uint32_t v_res)
{
    if (s_touch == NULL && jd9366_touch_prepare(pins, h_res, v_res) != ESP_OK) {
        return;
    }

    const lvgl_port_touch_cfg_t touch_config = {
        .disp = disp,
        .handle = s_touch,
    };
    if (lvgl_port_add_touch(&touch_config) == NULL) {
        ESP_LOGW(TAG, "⚠️ JD9366T 触摸注册到 LVGL 失败");
    } else {
        ESP_LOGI(TAG, "✅ JD9366T 触摸已注册到 LVGL");
    }
}

static esp_err_t jd9366_10_1in_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                        const lcd_touch_pins_t *touch_pins,
                                        esp_lcd_panel_handle_t *out_panel,
                                        esp_lcd_panel_handle_t *out_ctrl,
                                        esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;
    ESP_RETURN_ON_FALSE(out_panel, ESP_ERR_INVALID_ARG, TAG, "out_panel 为空");

    const gpio_config_t bl_config = {
        .pin_bit_mask = 1ULL << pin_bl,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&bl_config), TAG, "配置背光脚失败");
    gpio_set_level(pin_bl, 0);

    const esp_ldo_channel_config_t ldo_config = {
        .chan_id = MIPI_DSI_PHY_PWR_LDO_CHAN,
        .voltage_mv = MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_config, &s_phy_ldo), TAG,
                        "申请 DSI PHY LDO 失败");
    ESP_LOGI(TAG, "⚡ MIPI DSI PHY 电源已启用（LDO ch%d, %dmV）",
             MIPI_DSI_PHY_PWR_LDO_CHAN, MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV);

    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    const esp_lcd_dsi_bus_config_t bus_config = JD9366_PANEL_BUS_DSI_2CH_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus), TAG,
                        "新建 DSI 总线失败");

    esp_lcd_panel_io_handle_t io = NULL;
    const esp_lcd_dbi_io_config_t dbi_config = JD9366_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG,
                        "新建 DBI IO 失败");

    const esp_lcd_dpi_panel_config_t dpi_config =
        JD9366_800_1280_PANEL_60HZ_DPI_CONFIG(LCD_COLOR_PIXEL_FORMAT_RGB565);
    const jd9366_vendor_config_t vendor_config = {
        .init_cmds = NULL,
        .init_cmds_size = 0,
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
                        "新建 JD9366 面板失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "JD9366 面板复位失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "JD9366 面板初始化失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG,
                        "开启 JD9366 显示失败");

    gpio_set_level(pin_bl, 1);
    *out_panel = panel;
    if (out_ctrl) {
        *out_ctrl = panel;
    }
    if (out_io) {
        *out_io = io;
    }
    ESP_LOGI(TAG,
             "✅ JD9366 10.1 寸 MIPI LCD 初始化完成（%dx%d, RGB565, 2 Lane/1000Mbps）",
             JD9366_10_1IN_H_RES, JD9366_10_1IN_V_RES);
    return ESP_OK;
}

const lcd_panel_desc_t lcd_panel_jd9366_10_1in = {
    .name = "JD9366 10.1in",
    .h_res = JD9366_10_1IN_H_RES,
    .v_res = JD9366_10_1IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB565,
    // 保持范例的 300 行 PSRAM 双绘制缓冲，先验证面板再做全屏直刷调优。
    .buffer_px = JD9366_10_1IN_H_RES * 300,
    .double_buffer = true,
    .buff_dma = false,
    .buff_spiram = true,
    .sw_rotate = false,
    .direct_mode = false,
    .avoid_tearing = false,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = jd9366_10_1in_lcd_init,
    .touch_prepare = jd9366_touch_prepare,
    .touch_attach = jd9366_touch_attach,
};
