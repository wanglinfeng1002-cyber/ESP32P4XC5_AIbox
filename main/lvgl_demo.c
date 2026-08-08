// -*- coding: utf-8 -*-
// LVGL(9.x) + esp_lvgl_port 接入 MIPI 屏（型号见 lcd_panel_select.c） + GT911 触摸，作为摄像头预览画布。

#include "lvgl_demo.h"

#include "driver/i2c_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"

#include "lcd_panel.h"

static const char *TAG = "lvgl_demo";

// ====== GT911 触摸引脚（新原理图）======
#define TP_I2C_PORT  I2C_NUM_1
#define TP_PIN_SDA   GPIO_NUM_28   // TP_SDA
#define TP_PIN_SCL   GPIO_NUM_29   // TP_SCL
#define TP_PIN_INT   GPIO_NUM_27   // TP_INT
#define TP_PIN_RST   GPIO_NUM_NC   // 新原理图无 TP_RST
#define TP_I2C_HZ    400000

// 初始化 GT911，成功返回触摸句柄，失败返回 NULL（不致命）。
static esp_lcd_touch_handle_t touch_init(i2c_master_bus_handle_t bus)
{
    if (bus == NULL) {
        ESP_LOGW(TAG, "触摸 I2C 总线为空，跳过 GT911 初始化");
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
        ESP_LOGW(TAG, "触摸 I2C panel IO 创建失败");
        return NULL;
    }

    const lcd_panel_desc_t *panel_desc = lcd_panel_get_selected();
    esp_lcd_touch_config_t tcfg = {
        .x_max = panel_desc->h_res,
        .y_max = panel_desc->v_res,
        .rst_gpio_num = TP_PIN_RST,
        .int_gpio_num = TP_PIN_INT,
        .levels = { .reset = 0, .interrupt = 0 },
        .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },
    };
    esp_lcd_touch_handle_t touch = NULL;
    if (esp_lcd_touch_new_i2c_gt911(tp_io, &tcfg, &touch) != ESP_OK) {
        ESP_LOGW(TAG, "GT911 初始化失败（检查 TP_SCL=29/TP_SDA=28/TP_INT=27 及地址）");
        return NULL;
    }
    ESP_LOGI(TAG, "GT911 触摸初始化成功");
    return touch;
}

esp_err_t lvgl_demo_start(esp_lcd_panel_handle_t panel,
                          esp_lcd_panel_io_handle_t io,
                          i2c_master_bus_handle_t touch_i2c_bus)
{
    const lcd_panel_desc_t *panel_desc = lcd_panel_get_selected();

    ESP_LOGI(TAG, "初始化 LVGL 库");
    lv_init();

    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    if (lvgl_port_init(&port_cfg) != ESP_OK) {
        ESP_LOGE(TAG, "lvgl_port_init 失败");
        return ESP_FAIL;
    }

    // 接入 MIPI DSI 显示。
    // 关键性能点：直刷(direct_mode) + 防撕裂(avoid_tearing)。此时 esp_lvgl_port 直接拿
    // MIPI-DSI 面板自带的两块全屏帧缓冲(num_fbs=2)做 LVGL 绘制缓冲，按绝对坐标只重绘脏区，
    // 再用 vsync 在两块 FB 间切换——没有分块、没有额外拷贝、不撕裂。
    // 旧配置是 50 行的部分缓冲 + 单缓冲，整屏要分 ~15 次渲染刷新，这正是画面卡顿的根因。
    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io,
        .panel_handle = panel,
        .control_handle = NULL,
        .buffer_size = (uint32_t)(panel_desc->h_res * panel_desc->v_res), // direct_mode 要求全屏缓冲
        .double_buffer = true,
        .hres = panel_desc->h_res,
        .vres = panel_desc->v_res,
        .monochrome = false,
        .rotation = { .swap_xy = false, .mirror_x = false, .mirror_y = false },
        .flags = {
            .buff_dma = false,      // avoid_tearing 下直接用面板 FB，不再另行分配
            .buff_spiram = false,
            .sw_rotate = false,     // 无旋转，关掉软件旋转慢路径
            .direct_mode = true,    // 直刷：渲染到全屏 FB、绝对坐标
        },
    };
    const lvgl_port_display_dsi_cfg_t dpi_cfg = {
        .flags = { .avoid_tearing = true },
    };
    lv_display_t *disp = lvgl_port_add_disp_dsi(&disp_cfg, &dpi_cfg);
    if (disp == NULL) {
        ESP_LOGE(TAG, "lvgl_port_add_disp_dsi 失败");
        return ESP_FAIL;
    }

    // 触摸（非致命）
    esp_lcd_touch_handle_t touch = touch_init(touch_i2c_bus);
    if (touch) {
        const lvgl_port_touch_cfg_t touch_cfg = {
            .disp = disp,
            .handle = touch,
        };
        if (lvgl_port_add_touch(&touch_cfg) == NULL) {
            ESP_LOGW(TAG, "触摸注册到 LVGL 失败");
        } else {
            ESP_LOGI(TAG, "触摸已注册到 LVGL");
        }
    }

    if (lvgl_port_lock(0)) {
        lv_obj_t *screen = lv_screen_active();
        lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
        lvgl_port_unlock();
        ESP_LOGI(TAG, "LVGL 摄像头预览画布已创建");
    } else {
        ESP_LOGE(TAG, "lvgl_port_lock 失败");
        return ESP_FAIL;
    }

    return ESP_OK;
}
