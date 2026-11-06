// -*- coding: utf-8 -*-
#include "lcd_touch_gt911.h"

#include "driver/i2c_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"

static const char *TAG = "gt911_attach";

#define GT911_REG_CONFIG_START 0x8047
#define GT911_REG_INFO_START   0x8140
#define GT911_REG_STATUS       0x814E

void lcd_touch_gt911_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                            uint32_t h_res, uint32_t v_res)
{
    i2c_master_bus_handle_t bus = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_touch_handle_t touch = NULL;
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = pins->sda,
        .scl_io_num = pins->scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t ret = i2c_new_master_bus(&bus_cfg, &bus);
    if (ret != ESP_OK) {
        goto fail;
    }
    const esp_lcd_panel_io_i2c_config_t io_cfg = {
        .dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS,
        .control_phase_bytes = 1,
        .dc_bit_offset = 0,
        .lcd_cmd_bits = 16,
        .lcd_param_bits = 0,
        .flags.disable_control_phase = true,
        .scl_speed_hz = 400000,
    };
    ret = esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io);
    if (ret != ESP_OK) {
        goto fail;
    }
    const esp_lcd_touch_config_t cfg = {
        .x_max = h_res,
        .y_max = v_res,
        // GPIO26 由 LCD 完成共享复位，触摸不能再次拉动；
        // INT 置 NC 使 LVGL 採用定时器轮询模式，避免 GT911 残留状态寄存器(0x814E)锁住 INT 低电平或中断极性不一致导致触摸无响应。
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = GPIO_NUM_NC,
        .levels = {.reset = 0, .interrupt = 0},
        .flags = {.swap_xy = 0, .mirror_x = 0, .mirror_y = 0},
    };
    ret = esp_lcd_touch_new_i2c_gt911(io, &cfg, &touch);
    if (ret != ESP_OK) {
        goto fail;
    }

    uint8_t cfg_buf[7] = {0};
    uint8_t info_buf[11] = {0};
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    if (esp_lcd_panel_io_rx_param(io, GT911_REG_CONFIG_START, cfg_buf, sizeof(cfg_buf)) == ESP_OK &&
        esp_lcd_panel_io_rx_param(io, GT911_REG_INFO_START, info_buf, sizeof(info_buf)) == ESP_OK) {
        const uint16_t cfg_x = (uint16_t)cfg_buf[1] | ((uint16_t)cfg_buf[2] << 8);
        const uint16_t cfg_y = (uint16_t)cfg_buf[3] | ((uint16_t)cfg_buf[4] << 8);
        const uint16_t info_x = (uint16_t)info_buf[6] | ((uint16_t)info_buf[7] << 8);
        const uint16_t info_y = (uint16_t)info_buf[8] | ((uint16_t)info_buf[9] << 8);
        const uint16_t tp_x = info_x ? info_x : cfg_x;
        const uint16_t tp_y = info_y ? info_y : cfg_y;
        if (tp_x > 0 && tp_x != h_res) {
            scale_x = (float)h_res / (float)tp_x;
        }
        if (tp_y > 0 && tp_y != v_res) {
            scale_y = (float)v_res / (float)tp_y;
        }
        ESP_LOGI(TAG, "🔍 GT911 原生参数：CFG=%ux%u（SW1=0x%02X），INFO=%ux%u，缩放=%.3fx%.3f",
                 cfg_x, cfg_y, cfg_buf[6], info_x, info_y, scale_x, scale_y);
    }
    const uint8_t clear_zero = 0;
    (void)esp_lcd_panel_io_tx_param(io, GT911_REG_STATUS, &clear_zero, 1);

    const lvgl_port_touch_cfg_t port_cfg = {
        .disp = disp,
        .handle = touch,
        .scale = {
            .x = scale_x,
            .y = scale_y,
        },
    };
    if (!lvgl_port_add_touch(&port_cfg)) {
        ret = ESP_FAIL;
        goto fail;
    }
    ESP_LOGI(TAG, "✅ GT911 已连接到 LVGL（轮询模式），分辨率=%lux%lu",
             (unsigned long)h_res, (unsigned long)v_res);
    return;

fail:
    ESP_LOGW(TAG, "⚠️ GT911 挂载失败，SDA=%d/SCL=%d/INT=%d，原因=%s",
             pins->sda, pins->scl, pins->irq, esp_err_to_name(ret));
    if (touch) {
        esp_lcd_touch_del(touch);
    }
    if (io) {
        esp_lcd_panel_io_del(io);
    }
    if (bus) {
        i2c_del_master_bus(bus);
    }
}
