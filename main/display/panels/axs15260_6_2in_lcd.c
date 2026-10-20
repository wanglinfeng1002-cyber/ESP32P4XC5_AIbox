// -*- coding: utf-8 -*-
// AXS15260 452x1280 MIPI-DSI 屏（6.2 寸）+ 内置触摸，自包含为一份 lcd_panel_desc_t。
// 面板时序/初始化命令由组件 esp_lcd_axs15260 提供；引脚由 main.c 传入。

#include "axs15260_6_2in_lcd.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_lcd_axs15260.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_axs15260.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "lcd_panel.h"
#include "touch_recovery.h"

static const char *TAG = "axs15260_lcd";

// ============ MIPI DSI PHY 供电（内部 LDO，与 4 寸一致）============
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

// ============ 触摸 I2C 端口 ============
#define TP_I2C_PORT  I2C_NUM_0

static esp_ldo_channel_handle_t s_phy_ldo = NULL;
static axs15260_touch_handle_t s_axs_touch = NULL;

// ------------------------------------------------------------------
// 面板上电 + 初始化
// ------------------------------------------------------------------
static esp_err_t axs15260_lcd_init(gpio_num_t pin_rst, gpio_num_t pin_bl,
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

    // 2. 复位面板（AXS15260 上电时序：低 10ms → 高 170ms）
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
    vTaskDelay(pdMS_TO_TICKS(170));

    // 3. 新建 MIPI DSI 总线（2 lane, 1000Mbps，来自组件预设宏）
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = AXS15260_PANEL_BUS_DSI_2CH_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus), TAG, "新建 DSI 总线失败");

    // 4. DBI 命令接口（用于发送 AXS15260 初始化命令）
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_dbi_io_config_t dbi_config = AXS15260_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_config, &io), TAG, "新建 DBI IO 失败");

    // 5. DPI 视频时序（452x1280 60Hz, RGB888，全链路 24bpp）
    esp_lcd_dpi_panel_config_t dpi_config =
        AXS15260_452_1280_PANEL_60HZ_DPI_CONFIG(LCD_COLOR_FMT_RGB888);
    dpi_config.num_fbs = 2;
    dpi_config.in_color_format = LCD_COLOR_FMT_RGB888;
    dpi_config.out_color_format = LCD_COLOR_FMT_RGB888;

    // 6. 创建 AXS15260 面板
    axs15260_vendor_config_t vendor_config = {
        .mipi_config = {
            .dsi_bus = dsi_bus,
            .dpi_config = &dpi_config,
            .lane_num = AXS15260_MIPI_LANES,
        },
        .flags = { .use_mipi_interface = 1 },
    };
    const esp_lcd_panel_dev_config_t lcd_dev_config = {
        .reset_gpio_num = pin_rst,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 24,
        .vendor_config = (void *)&vendor_config,
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_axs15260(io, &lcd_dev_config, &panel), TAG, "新建 AXS15260 面板失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "开显示失败");

    // 7. 开背光
    gpio_set_level(pin_bl, 1);

    // 8. 对外返回底层 DPI 面板句柄：防撕裂显示要从真正的 DPI 面板取帧缓冲（lcd_display.c）
    //    来注册色彩传输完成回调；若返回 vendor 包装句柄会解引用空指针崩溃。
    esp_lcd_panel_handle_t dpi_panel = esp_lcd_axs15260_get_dpi_panel(panel);
    *out_panel = dpi_panel ? dpi_panel : panel;
    if (out_ctrl) {
        *out_ctrl = panel;   // 控制面板用 vendor 包装（swap/mirror 等命令走它）
    }
    if (out_io) {
        *out_io = io;
    }
    ESP_LOGI(TAG, "✅ AXS15260 MIPI LCD 初始化完成（%dx%d, RGB888）",
             AXS15260_LCD_HOR_RES, AXS15260_LCD_VER_RES);
    return ESP_OK;
}

// ------------------------------------------------------------------
// 内置触摸：INT 事件模式（移植自范例 esp32p4_6.2in_axs15260d 修复版）
// ⚠️ AXS15260 空闲时读 I2C 会让芯片内部寄存器指针漫游，返回确定性乱帧
//    （"状态字段异常"刷屏的根源）。因此 LVGL indev 用 EVENT 模式只读缓存，
//    仅在触摸 INT 事件后由专门任务读 I2C 并推送给 LVGL。
// ------------------------------------------------------------------
#define TOUCH_TASK_STACK_SIZE 4096
#define TOUCH_TASK_PRIORITY   5

static lv_indev_t *s_indev = NULL;
static TaskHandle_t s_touch_task = NULL;
static int16_t s_last_x = 0;
static int16_t s_last_y = 0;
static lv_indev_state_t s_touch_state = LV_INDEV_STATE_RELEASED;

// LVGL 读回调：只返回缓存状态，绝不直接访问 I2C
static void axs_indev_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->point.x = s_last_x;
    data->point.y = s_last_y;
    data->state = s_touch_state;
}

// 驱动 INT 回调（ISR 上下文）：唤醒触摸任务
static void IRAM_ATTR axs_touch_isr_cb(axs15260_touch_handle_t handle, void *user_data)
{
    (void)handle;
    (void)user_data;
    if (s_touch_task) {
        BaseType_t task_woken = pdFALSE;
        vTaskNotifyGiveFromISR(s_touch_task, &task_woken);
        portYIELD_FROM_ISR(task_woken);
    }
}

// 触摸任务：INT 事件到来才读 I2C，更新缓存并推送 LVGL
static void axs_touch_task(void *arg)
{
    (void)arg;
    lcd_touch_recovery_t recovery = {0};
    ESP_LOGI(TAG, "✅ 触摸中断任务已启动");
    while (true) {
        const bool notified = ulTaskNotifyTake(pdFALSE, pdMS_TO_TICKS(100)) > 0;
        if (lcd_touch_recovery_expired(&recovery) && s_indev && lvgl_port_lock(0)) {
            s_touch_state = LV_INDEV_STATE_RELEASED;
            lv_indev_read(s_indev);
            lvgl_port_unlock();
        }
        if (!notified) {
            continue;
        }
        do {
            axs15260_touch_data_t td = {0};
            esp_err_t ret = axs15260_touch_read(s_axs_touch, &td);
            if (ret != ESP_OK || td.point_num == 0) {
                if (ret != ESP_ERR_NOT_FOUND) {
                    lcd_touch_recovery_mark_error(&recovery);
                }
                continue;
            }
            lcd_touch_recovery_mark_valid(&recovery);
            const axs15260_touch_point_t *point = &td.points[0];
            // EVENT 模式下由我们主动触发 LVGL 读取缓存
            if (s_indev && lvgl_port_lock(0)) {
                s_last_x = point->x;
                s_last_y = point->y;
                s_touch_state = point->event == AXS15260_TOUCH_EVT_UP
                                    ? LV_INDEV_STATE_RELEASED
                                    : LV_INDEV_STATE_PRESSED;
                lv_indev_read(s_indev);
                lvgl_port_unlock();
            }
        } while (ulTaskNotifyTake(pdFALSE, 0) > 0);
    }
}

static void axs15260_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                                  uint32_t h_res, uint32_t v_res)
{
    axs15260_touch_config_t cfg = {
        .i2c_sda = pins->sda,
        .i2c_scl = pins->scl,
        // ⚠️ 触摸复位与 LCD 共用 GPIO26，且本驱动在 touch_new 里会打复位脉冲。
        //    面板初始化完成后再脉冲会把 LCD 一起复位成黑屏——必须传 NC，
        //    共享复位已由 lcd_init 完成（触摸随 LCD 一同复位过了）。
        .rst_gpio = GPIO_NUM_NC,
        .int_gpio = pins->irq,
        .i2c_port = TP_I2C_PORT,
        .i2c_freq_hz = AXS15260_TOUCH_I2C_FREQ_HZ,
        .x_max = h_res,
        .y_max = v_res,
        .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },
    };
    if (axs15260_touch_new(&cfg, &s_axs_touch) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ AXS15260 触摸初始化失败（检查 SDA=%d/SCL=%d/INT=%d 及地址 0x3B）",
                 pins->sda, pins->scl, pins->irq);
        return;
    }

    // LVGL indev 创建也需在 lvgl_port 锁内（与渲染任务共享 LVGL 状态）
    if (lvgl_port_lock(0)) {
        s_indev = lv_indev_create();
        if (s_indev) {
            lv_indev_set_type(s_indev, LV_INDEV_TYPE_POINTER);
            lv_indev_set_read_cb(s_indev, axs_indev_read_cb);
            lv_indev_set_mode(s_indev, LV_INDEV_MODE_EVENT);
            lv_indev_set_display(s_indev, disp);
        }
        lvgl_port_unlock();
    }
    if (!s_indev) {
        ESP_LOGW(TAG, "创建 AXS15260 输入设备失败");
        goto fail;
    }
    if (xTaskCreate(axs_touch_task, "axs_touch", TOUCH_TASK_STACK_SIZE, NULL,
                    TOUCH_TASK_PRIORITY, &s_touch_task) != pdPASS) {
        ESP_LOGW(TAG, "创建触摸中断任务失败");
        goto fail;
    }

    if (axs15260_touch_register_cb(s_axs_touch, axs_touch_isr_cb, NULL) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 注册触摸 INT 回调失败");
        goto fail;
    }
    ESP_LOGI(TAG, "✅ AXS15260 触摸已按 INT 事件模式挂到 LVGL");
    return;

fail:
    if (s_touch_task) {
        vTaskDelete(s_touch_task);
        s_touch_task = NULL;
    }
    if (s_indev && lvgl_port_lock(0)) {
        lv_indev_delete(s_indev);
        s_indev = NULL;
        lvgl_port_unlock();
    }
    axs15260_touch_del(s_axs_touch);
    s_axs_touch = NULL;
}

// ------------------------------------------------------------------
// 面板描述
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_axs15260_6_2in = {
    .name = "AXS15260 6.2in",
    .h_res = AXS15260_LCD_HOR_RES,
    .v_res = AXS15260_LCD_VER_RES,
    .color_format = LV_COLOR_FORMAT_RGB888,
    .init_rotation = LV_DISPLAY_ROTATION_90,
    .task_stack = 16384,
    .lcd_init = axs15260_lcd_init,
    .touch_attach = axs15260_touch_attach,
};
