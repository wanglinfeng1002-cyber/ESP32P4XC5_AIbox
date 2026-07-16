// -*- coding: utf-8 -*-
// FL7703 4 寸 720x720 MIPI-DSI 屏 + FT6336U 触摸，自包含为一份 lcd_panel_desc_t。
// 面板时序/初始化命令由组件 esp_lcd_fl7703 提供（FL7703_720_720_PANEL_CONFIG 等预设宏）。
// 移植自 \\192.168.31.41\esp32\...\esp32-p4_4-in_-fl7703-ni_-lvgl9，差异：
//   - 引脚改为本板(AIbox)：RST/BL 由 main.c 传入，触摸 I2C 用 GPIO28/29、INT 用 GPIO27
//     （范例为 LCD RST=24/BL=29，触摸 SDA=26/SCL=27/RST=28/INT=25）；
//   - 触摸复位一律传 NC，见 fl7703_touch_attach 内注释；
//   - LVGL indev 创建移到 lvgl_port 锁内（范例未加锁，本工程渲染任务会与之竞态）。
// 注意：本屏与 lcd_panel_st7703_4in 同为 4 寸 720x720，但面板与触摸芯片都不同，互不通用。

#include "fl7703_4in_lcd.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_fl7703.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_ft6336u.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"

#include "lcd_panel.h"

static const char *TAG = "fl7703_lcd";

// ============ MIPI DSI PHY 供电（内部 LDO，与其他屏一致）============
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

#define LCD_BIT_PER_PIXEL               16

// ============ 触摸参数 ============
#define TP_I2C_PORT        I2C_NUM_0
#define TP_I2C_HZ          400000
// 本批次模组的 FT6336U 为定制地址 0x48（通用件多为 0x38），与范例一致
#define TP_FT6336U_ADDR    0x48
// 触摸灵敏度等级 1~5，沿用范例的 4
#define TP_SENSITIVITY     4

static esp_ldo_channel_handle_t s_phy_ldo = NULL;
static esp_touch_ft6336u_handle_t s_touch = NULL;

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t fl7703_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                 const lcd_touch_pins_t *touch_pins,
                                 esp_lcd_panel_handle_t *out_panel,
                                 esp_lcd_panel_handle_t *out_ctrl,
                                 esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;   // 触摸在 touch_attach 里创建（GPIO26 的共享复位已在本函数完成）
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

    // 2. 新建 MIPI DSI 总线（2 lane, 750Mbps，来自组件预设宏）
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = FL7703_PANEL_BUS_DSI_2CH_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus), TAG, "新建 DSI 总线失败");

    // 3. DBI 命令接口
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_dbi_io_config_t dbi_config = FL7703_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG, "新建 DBI IO 失败");

    // 4. DPI 视频时序（720x720 RGB565, DPI 50MHz）
    esp_lcd_dpi_panel_config_t dpi_config = FL7703_720_720_PANEL_CONFIG();
    dpi_config.num_fbs = 2;

    // 5. 创建 FL7703 面板（用组件自带的 FL7703NI 厂家初始化序列）
    fl7703_vendor_config_t vendor_config = FL7703_VENDOR_CONFIG_DEFAULT(dsi_bus, &dpi_config);
    const esp_lcd_panel_dev_config_t lcd_dev_config = {
        .reset_gpio_num = pin_rst,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = LCD_BIT_PER_PIXEL,
        .vendor_config = (void *)&vendor_config,
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_fl7703(io, &lcd_dev_config, &panel), TAG, "新建 FL7703 面板失败");
    // GPIO26 的复位脉冲同时复位 LCD 与 FT6336U，触摸随后按已复位状态创建
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "面板复位失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "开显示失败");

    // 6. 开背光
    gpio_set_level(pin_bl, 1);

    // FL7703 驱动直接返回底层 DPI 面板句柄（仅覆写其操作函数），绘制面板即控制面板
    *out_panel = panel;
    if (out_ctrl) {
        *out_ctrl = panel;
    }
    if (out_io) {
        *out_io = io;
    }
    ESP_LOGI(TAG, "✅ FL7703 MIPI LCD 初始化完成（%dx%d, RGB565）",
             FL7703_LCD_H_RES, FL7703_LCD_V_RES);
    return ESP_OK;
}

// ------------------------------------------------------------------
// FT6336U 触摸（自定义 API，手工挂 LVGL indev）
// ------------------------------------------------------------------
// LVGL 读回调：读一个触摸点喂给 LVGL
static void fl7703_indev_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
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

static void fl7703_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                                uint32_t h_res, uint32_t v_res)
{
    esp_touch_ft6336u_config_t tp_cfg = ESP_TOUCH_FT6336U_CONFIG_DEFAULT();
    tp_cfg.x_max = h_res;
    tp_cfg.y_max = v_res;
    tp_cfg.int_gpio_num = pins->irq;
    // ⚠️ 触摸复位与 LCD 共用 GPIO26：FT6336U 驱动在 rst_gpio_num >= 0 时会打
    //    低 10ms 的复位脉冲，面板初始化后再脉冲会把 LCD 复位成黑屏——必须传 NC
    //    （共享复位已由 lcd_init 完成）。
    tp_cfg.rst_gpio_num = -1;

    esp_touch_ft6336u_i2c_config_t i2c_cfg = ESP_TOUCH_FT6336U_I2C_CONFIG_DEFAULT();
    i2c_cfg.i2c_num = TP_I2C_PORT;
    i2c_cfg.sda_gpio_num = pins->sda;
    i2c_cfg.scl_gpio_num = pins->scl;
    i2c_cfg.i2c_clk_hz = TP_I2C_HZ;
    i2c_cfg.device_address = TP_FT6336U_ADDR;

    const esp_err_t ret = esp_touch_ft6336u_new(&i2c_cfg, &tp_cfg, &s_touch);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ FT6336U 初始化失败（SDA=%d/SCL=%d/INT=%d, 地址 0x%02X）：%s",
                 pins->sda, pins->scl, pins->irq, TP_FT6336U_ADDR, esp_err_to_name(ret));
        s_touch = NULL;
        return;
    }
    esp_touch_ft6336u_set_sensitivity(s_touch, TP_SENSITIVITY);

    // LVGL indev 创建也需在 lvgl_port 锁内（与渲染任务共享 LVGL 状态）
    if (lvgl_port_lock(0)) {
        lv_indev_t *indev = lv_indev_create();
        lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(indev, fl7703_indev_read_cb);
        lv_indev_set_display(indev, disp);
        lvgl_port_unlock();
    }
    ESP_LOGI(TAG, "✅ FT6336U 触摸已挂到 LVGL");
}

// ------------------------------------------------------------------
// 面板描述（720x720，缓冲参数沿用范例的实测配置）
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_fl7703_4in = {
    .name = "FL7703 4in",
    .h_res = FL7703_LCD_H_RES,
    .v_res = FL7703_LCD_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB565,
    .buffer_px = FL7703_LCD_H_RES * 50,
    .double_buffer = true,
    .buff_dma = false,
    .buff_spiram = false,
    .sw_rotate = false,
    .direct_mode = false,
    .avoid_tearing = false,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = fl7703_lcd_init,
    .touch_attach = fl7703_touch_attach,
};
