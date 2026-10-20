#include "lcd_touch_gt911.h"

#include "driver/i2c_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"

static const char *TAG = "gt911_attach";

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
        // GPIO26 由 LCD 完成共享复位，触摸不能再次拉动。
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = pins->irq,
        .levels = {.reset = 0, .interrupt = 0},
        .flags = {.swap_xy = 0, .mirror_x = 0, .mirror_y = 0},
    };
    ret = esp_lcd_touch_new_i2c_gt911(io, &cfg, &touch);
    if (ret != ESP_OK) {
        goto fail;
    }
    const lvgl_port_touch_cfg_t port_cfg = {.disp = disp, .handle = touch};
    if (!lvgl_port_add_touch(&port_cfg)) {
        ret = ESP_FAIL;
        goto fail;
    }
    ESP_LOGI(TAG, "GT911 已连接到 LVGL，分辨率=%lux%lu",
             (unsigned long)h_res, (unsigned long)v_res);
    return;

fail:
    ESP_LOGW(TAG, "GT911 挂载失败，SDA=%d/SCL=%d/INT=%d，原因=%s",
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
