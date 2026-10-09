// -*- coding: utf-8 -*-
// GX610 12 寸 140x1920 MIPI-DSI 条形屏 + 内置触摸，自包含为一份 lcd_panel_desc_t。
// 面板时序/初始化命令由组件 esp_lcd_gx610 提供（与 AXS15260 同族）。物理竖屏
// 140x1920，本工程按范例做横屏：LVGL 逻辑 1920x140，软件旋转 90° 写入物理帧缓冲。
// 引脚由 main.c 传入（与其他屏共用 DSI 接口）。
// 同时导出无触摸版 lcd_panel_gx610_12in_notouch（模组不带 TW3118，显示参数相同）。

#include "gx610_12in_lcd.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_gx610.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_gx610.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "lcd_panel.h"

static const char *TAG = "gx610_lcd";

// ============ MIPI DSI PHY 供电（内部 LDO，与其他屏一致）============
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

// ============ 触摸 I2C 端口 ============
#define TP_I2C_PORT  I2C_NUM_0

// ============ 触摸坐标方向 ============
// TW3118 上报的原生坐标是「X 沿 1920 长边、Y 沿 140 短边」（实测原始点 X=1464,Y=7），
// 而 LVGL indev 需要的是未旋转的物理竖屏坐标（x∈[0,140), y∈[0,1920)），
// 所以必须 swap_xy=1。旋转 90° 由 LVGL 的 lv_display_rotate_point() 完成，驱动不参与。
// 若实机发现某个轴方向相反：长边（LVGL 的 X）改 GX610_TP_MIRROR_Y，
// 短边（LVGL 的 Y）改 GX610_TP_MIRROR_X。
#define GX610_TP_SWAP_XY   1
#define GX610_TP_MIRROR_X  0
#define GX610_TP_MIRROR_Y  0

static esp_ldo_channel_handle_t s_phy_ldo = NULL;
static gx610_touch_handle_t s_gx610_touch = NULL;
static bool s_gx610_touch_prepare_attempted = false;
static lcd_touch_listen_cb_t s_touch_listen_cb = NULL;
static void *s_touch_listen_user = NULL;

static esp_err_t gx610_touch_prepare(const lcd_touch_pins_t *pins,
                                     uint32_t h_res, uint32_t v_res);

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t gx610_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                const lcd_touch_pins_t *touch_pins,
                                esp_lcd_panel_handle_t *out_panel,
                                esp_lcd_panel_handle_t *out_ctrl,
                                esp_lcd_panel_io_handle_t *out_io)
{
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

    // 2. GPIO26 同时复位 LCD 与 TW3118（低 10ms）
    gpio_config_t rst_cfg = {
        .pin_bit_mask = 1ULL << pin_rst,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&rst_cfg), TAG, "复位脚配置失败");
    gpio_set_level(pin_rst, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(pin_rst, 1);

    /*
     * 厂家流程要求在 TW3118 复位释放后尽快建立 I2C/INT 并处理首次事件。
     * 若先发送约 630 ms 的 LCD 命令，PON 短脉冲会在 GPIO27 注册前丢失。
     * 先等待触摸数字核启动 10 ms，再创建触摸；随后补足 LCD 的复位释放时间。
     */
    vTaskDelay(pdMS_TO_TICKS(10));
    if (touch_pins) {
        const esp_err_t touch_ret = gx610_touch_prepare(
            touch_pins, GX610_TOUCH_H_RES, GX610_TOUCH_V_RES);
        if (touch_ret != ESP_OK) {
            ESP_LOGW(TAG, "⚠️ 共享复位释放后立即创建触摸失败：%s，继续初始化 LCD",
                     esp_err_to_name(touch_ret));
        }
    }
    vTaskDelay(pdMS_TO_TICKS(160));

    // 3. 新建 MIPI DSI 总线（2 lane, 500Mbps，来自组件预设宏）
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = GX610_PANEL_BUS_DSI_2CH_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus), TAG, "新建 DSI 总线失败");

    // 4. DBI 命令接口
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_dbi_io_config_t dbi_config = GX610_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG, "新建 DBI IO 失败");

    // 5. DPI 视频时序（140x1920 50Hz, RGB565）
    esp_lcd_dpi_panel_config_t dpi_config =
        GX610_140_1920_PANEL_50HZ_DPI_CONFIG(LCD_COLOR_PIXEL_FORMAT_RGB565);
    dpi_config.num_fbs = 2;
    dpi_config.in_color_format = LCD_COLOR_FMT_RGB565;
    dpi_config.out_color_format = LCD_COLOR_FMT_RGB565;
    // 🔑 GX610 必须禁止 LP 消隐（强制连续 HS），否则每行起点错采 → 整屏水平偏移。
    dpi_config.flags.disable_lp = true;

    // 6. 创建 GX610 面板
    gx610_vendor_config_t vendor_config = {
        .mipi_config = {
            .dsi_bus = dsi_bus,
            .dpi_config = &dpi_config,
            .lane_num = GX610_MIPI_LANES,
        },
        .flags = { .use_mipi_interface = 1 },
    };
    const esp_lcd_panel_dev_config_t lcd_dev_config = {
        .reset_gpio_num = pin_rst,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = (void *)&vendor_config,
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_gx610(io, &lcd_dev_config, &panel), TAG, "新建 GX610 面板失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "开显示失败");

    // 7. 开背光
    gpio_set_level(pin_bl, 1);

    // 8. 对外返回底层 DPI 面板句柄：lvgl_port_add_disp_dsi 需要真正的 DPI 面板
    //    来注册色彩传输完成回调；若返回 vendor 包装句柄会解引用空指针崩溃。
    esp_lcd_panel_handle_t dpi_panel = esp_lcd_gx610_get_dpi_panel(panel);
    *out_panel = dpi_panel ? dpi_panel : panel;
    if (out_ctrl) {
        *out_ctrl = panel;
    }
    if (out_io) {
        *out_io = io;
    }
    ESP_LOGI(TAG, "✅ GX610 MIPI LCD 初始化完成（%dx%d, RGB565）",
             GX610_LCD_H_RES, GX610_LCD_V_RES);
    return ESP_OK;
}

// ------------------------------------------------------------------
// 内置触摸（自定义 API，手工挂 LVGL indev）
// ------------------------------------------------------------------
// LVGL 读回调：读一个触摸点喂给 LVGL（物理竖屏坐标，LVGL 按 display 旋转自动映射）
static void gx610_indev_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    gx610_touch_data_t td = {0};
    if (s_gx610_touch && gx610_touch_read(s_gx610_touch, &td) == ESP_OK && td.point_num > 0) {
        data->point.x = td.points[0].x;
        data->point.y = td.points[0].y;
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

static esp_err_t gx610_touch_prepare(const lcd_touch_pins_t *pins,
                                     uint32_t h_res, uint32_t v_res)
{
    s_gx610_touch_prepare_attempted = true;
    if (s_gx610_touch) {
        return ESP_OK;
    }

    ESP_LOGI(TAG, "🔍 LCD 共享复位完成后探测 GX610 触摸总线");
    gx610_touch_config_t cfg = {
        .i2c_sda = pins->sda,
        .i2c_scl = pins->scl,
        .rst_gpio = pins->rst,
        .int_gpio = pins->irq,
        .i2c_port = TP_I2C_PORT,
        .i2c_freq_hz = GX610_TOUCH_I2C_FREQ_HZ,
        .x_max = h_res,
        .y_max = v_res,
        .flags = {
            .swap_xy = GX610_TP_SWAP_XY,
            .mirror_x = GX610_TP_MIRROR_X,
            .mirror_y = GX610_TP_MIRROR_Y,
            .shared_reset = 1,
        },
    };
    const esp_err_t ret = gx610_touch_new(&cfg, &s_gx610_touch);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG,
                 "⚠️ LCD 初始化后触摸创建失败（SDA=%d/SCL=%d/INT=%d/RST=%d）：%s",
                 pins->sda, pins->scl, pins->irq, pins->rst, esp_err_to_name(ret));
        return ret;
    }
    ESP_LOGI(TAG, "✅ GX610 触摸已在 LCD 共享复位完成后创建");
    return ESP_OK;
}

// 驱动事件任务上下文：把 TW31xx 的完整多点帧转成面板无关的 lcd_touch_point_t。
// 坐标是物理竖屏坐标（x∈[0,140), y∈[0,1920)），旋转映射由监听者按显示状态处理。
static void gx610_touch_data_forward(const gx610_touch_data_t *data, void *user_data)
{
    (void)user_data;
    const lcd_touch_listen_cb_t cb = s_touch_listen_cb;
    if (!cb) {
        return;
    }

    lcd_touch_point_t points[GX610_TOUCH_MAX_POINTS];
    int count = data->point_num;
    if (count > GX610_TOUCH_MAX_POINTS) {
        count = GX610_TOUCH_MAX_POINTS;
    }
    for (int i = 0; i < count; ++i) {
        points[i].x = data->points[i].x;
        points[i].y = data->points[i].y;
        points[i].id = data->points[i].id;
    }
    cb(points, count, s_touch_listen_user);
}

// 多点直连注册（lcd_panel_desc_t.touch_listen）。触摸未创建成功时返回错误，
// 调用方应退回 LVGL 单点路径。
static esp_err_t gx610_touch_listen(lcd_touch_listen_cb_t cb, void *user_data)
{
    if (!s_gx610_touch) {
        return ESP_ERR_INVALID_STATE;
    }
    s_touch_listen_user = user_data;
    s_touch_listen_cb = cb;
    return gx610_touch_register_data_cb(s_gx610_touch, gx610_touch_data_forward, NULL);
}

static void gx610_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                               uint32_t h_res, uint32_t v_res)
{
    if (!s_gx610_touch && !s_gx610_touch_prepare_attempted) {
        gx610_touch_prepare(pins, h_res, v_res);
    }
    if (!s_gx610_touch) {
        ESP_LOGW(TAG, "⚠️ GX610 触摸预初始化未成功，跳过 LVGL 输入设备挂载");
        return;
    }
    // LVGL indev 创建也需在 lvgl_port 锁内（与渲染任务共享 LVGL 状态）
    if (lvgl_port_lock(0)) {
        lv_indev_t *indev = lv_indev_create();
        lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(indev, gx610_indev_read_cb);
        lv_indev_set_display(indev, disp);
        lvgl_port_unlock();
    }
    ESP_LOGI(TAG, "✅ GX610 触摸已挂到 LVGL");
}

// ------------------------------------------------------------------
// 面板描述（物理竖屏 140x1920，初始旋转 90° 做横屏 1920x140）
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_gx610_12in = {
    .name = "GX610 12in",
    .h_res = GX610_LCD_H_RES,
    .v_res = GX610_LCD_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB565,
    .buffer_px = GX610_LCD_H_RES * GX610_LCD_V_RES / 4,
    .double_buffer = true,
    .buff_dma = false,
    .buff_spiram = true,
    .sw_rotate = true,
    .direct_mode = false,
    .avoid_tearing = false,
    .init_rotation = LV_DISPLAY_ROTATION_90,
    .task_stack = 16384,
    .lcd_init = gx610_lcd_init,
    .touch_prepare = gx610_touch_prepare,
    .touch_attach = gx610_touch_attach,
    .touch_listen = gx610_touch_listen,
};

// ------------------------------------------------------------------
// 无触摸版本：同一块 GX610 面板，模组不带 TW3118 触摸。
// 不在共享复位后探测 I2C，也不挂 LVGL indev；显示参数与触摸版完全一致。
// ------------------------------------------------------------------
static esp_err_t gx610_lcd_init_notouch(gpio_num_t pin_rst, gpio_num_t pin_bl,
                                        const lcd_touch_pins_t *touch_pins,
                                        esp_lcd_panel_handle_t *out_panel,
                                        esp_lcd_panel_handle_t *out_ctrl,
                                        esp_lcd_panel_io_handle_t *out_io)
{
    (void)touch_pins;
    return gx610_lcd_init(pin_rst, pin_bl, NULL, out_panel, out_ctrl, out_io);
}

const lcd_panel_desc_t lcd_panel_gx610_12in_notouch = {
    .name = "GX610 12in 无触摸",
    .h_res = GX610_LCD_H_RES,
    .v_res = GX610_LCD_V_RES,
    .color_format = LV_COLOR_FORMAT_RGB565,
    .buffer_px = GX610_LCD_H_RES * GX610_LCD_V_RES / 4,
    .double_buffer = true,
    .buff_dma = false,
    .buff_spiram = true,
    .sw_rotate = true,
    .direct_mode = false,
    .avoid_tearing = false,
    .init_rotation = LV_DISPLAY_ROTATION_90,
    .task_stack = 16384,
    .lcd_init = gx610_lcd_init_notouch,
    .touch_prepare = NULL,
    .touch_attach = NULL,
    .touch_listen = NULL,
};
