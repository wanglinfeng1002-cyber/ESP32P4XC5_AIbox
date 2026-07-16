// -*- coding: utf-8 -*-
// JD9365 10.1 寸 800x1280 MIPI-DSI 竖屏（本批次无触摸），自包含为一份 lcd_panel_desc_t。
// DSI/DPI 时序与初始化命令由组件 esp_lcd_jd9365 提供（宏 JD9365_800_1280_PANEL_60HZ_DPI_CONFIG）。
// 移植自 E:\ESP32P4\ESP32P4-10.1IN-JD9366，差异：
//   - 引脚改为本板(AIbox) RST=26/BL=30，由 main.c 传入（原范例 RST=24/BL=29）；
//   - 背光沿用本工程的 GPIO 开关方式，不再单独占用 LEDC 通道做 PWM 调光。

#include "jd9365_10_1in_lcd.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_jd9365.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "lvgl.h"

#include "lcd_panel.h"

static const char *TAG = "jd9365_10_1in";

// ============ MIPI DSI 参数（与范例一致）============
#define LCD_BIT_PER_PIXEL               16
#define LCD_MIPI_DSI_LANE_NUM           2
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

static esp_ldo_channel_handle_t s_phy_ldo = NULL;

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t jd9365_10_1in_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                        const lcd_touch_pins_t *touch_pins,
                                        esp_lcd_panel_handle_t *out_panel,
                                        esp_lcd_panel_handle_t *out_ctrl,
                                        esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;   // 本批次屏幕无触摸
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

    // 2. 新建 MIPI DSI 总线（2 lane, 1500Mbps，来自组件预设宏）
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = JD9365_PANEL_BUS_DSI_2CH_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus), TAG, "新建 DSI 总线失败");

    // 3. DBI 命令接口
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_dbi_io_config_t dbi_config = JD9365_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG, "新建 DBI IO 失败");

    // 4. DPI 视频时序（800x1280 60Hz, RGB565, DPI 80MHz）
    esp_lcd_dpi_panel_config_t dpi_config =
        JD9365_800_1280_PANEL_60HZ_DPI_CONFIG(LCD_COLOR_PIXEL_FORMAT_RGB565);
    // LVGL DSI 避撕裂模式要求至少 2 个 DPI 帧缓冲
    dpi_config.num_fbs = 2;

    // 5. 创建 JD9365 面板（init_cmds=NULL 用组件内置的厂家默认序列）
    jd9365_vendor_config_t vendor_config = {
        .init_cmds = NULL,
        .init_cmds_size = 0,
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
    // 复位时序（高 5ms → 低 10ms → 高 120ms）由驱动的 reset 实现完成
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "面板复位失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");
    // 本批次模组的扫描方向与 LVGL 坐标相反，需同时镜像 X/Y（对应范例的 mirror_x/mirror_y）
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(panel, true, true), TAG, "设置镜像失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "开显示失败");

    // 6. 开背光
    gpio_set_level(pin_bl, 1);

    // JD9365 驱动直接返回底层 DPI 面板句柄（仅覆写其操作函数），绘制面板即控制面板
    *out_panel = panel;
    if (out_ctrl) {
        *out_ctrl = panel;
    }
    if (out_io) {
        *out_io = io;
    }
    ESP_LOGI(TAG, "✅ JD9365(10.1in) MIPI LCD 初始化完成（%dx%d, RGB565）",
             JD9365_10_1IN_H_RES, JD9365_10_1IN_V_RES);
    return ESP_OK;
}

// ------------------------------------------------------------------
// 面板描述（竖屏 800x1280，无触摸）
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_jd9365_10_1in = {
    .name = "JD9365 10.1in",
    .h_res = JD9365_10_1IN_H_RES,
    .v_res = JD9365_10_1IN_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB565,
    // direct mode 要求整屏缓冲，双缓冲共约 4MB，放 PSRAM
    .buffer_px = JD9365_10_1IN_H_RES * JD9365_10_1IN_V_RES,
    .double_buffer = true,
    .buff_dma = false,
    .buff_spiram = true,
    .sw_rotate = false,
    .direct_mode = true,
    .avoid_tearing = true,
    .init_rotation = LV_DISPLAY_ROTATION_0,
    .task_stack = 16384,
    .lcd_init = jd9365_10_1in_lcd_init,
    .touch_attach = NULL,
};
