// -*- coding: utf-8 -*-
// AXS15260D 6.2 寸屏，优先使用 CST826，兼容旧批次内置触摸。
// 面板时序/初始化命令由组件 esp_lcd_axs15260 提供；引脚由 main.c 传入。

#include "axs15260_6_2in_lcd.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_clk_tree.h"
#include "esp_private/esp_clk_tree_common.h"
#include "esp_lcd_axs15260.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_axs15260.h"
#include "esp_lcd_touch_cst826.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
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

// ESP-IDF 6.1 的 DPI 使用整数分频，默认 240 MHz 无法得到 61 MHz。
// 驱动先查询频率再获取时钟引用，须预先使能 APLL。升级时复核私有接口和引用计数。
static esp_err_t axs_create_panel(esp_lcd_panel_io_handle_t io,
                                  const esp_lcd_panel_dev_config_t *cfg,
                                  esp_lcd_panel_handle_t *panel)
{
    const uint32_t target = AXS15260_DCLK_MHZ * 1000000U;
    uint32_t actual = 0;
    ESP_RETURN_ON_ERROR(esp_clk_tree_enable_src(SOC_MOD_CLK_APLL, true), TAG, "启用 APLL 失败");
    esp_err_t ret = esp_clk_tree_src_set_freq_hz(SOC_MOD_CLK_APLL, target, &actual);
    if (ret == ESP_OK && actual >= target - 1000 && actual <= target + 1000) {
        ESP_LOGI(TAG, "面板 APLL 时钟 %lu Hz", (unsigned long)actual);
        ret = esp_lcd_new_panel_axs15260(io, cfg, panel);
    } else {
        ESP_LOGE(TAG, "面板 APLL 设频失败，实际 %lu Hz，返回 %s",
                 (unsigned long)actual, esp_err_to_name(ret));
        if (ret == ESP_OK) ret = ESP_ERR_INVALID_STATE;
    }
    esp_clk_tree_enable_src(SOC_MOD_CLK_APLL, false);
    return ret;
}

static esp_err_t axs_start_backlight(gpio_num_t pin)
{
    // Gamma 2.0，10 位周期含 1024 个计数，85% 映射到 740 个高电平计数。
    const uint32_t percent = 85;
    const uint32_t duty = (percent * percent * 1024U + 5000U) / 10000U;
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .timer_num = LEDC_TIMER_0,
        .duty_resolution = LEDC_TIMER_10_BIT, .freq_hz = 10000, .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t channel = {
        .gpio_num = pin, .speed_mode = timer.speed_mode, .timer_sel = timer.timer_num,
        .channel = LEDC_CHANNEL_0, .duty = duty,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "配置背光定时器失败");
    ESP_RETURN_ON_ERROR(gpio_reset_pin(pin), TAG, "释放背光引脚失败");
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel), TAG, "配置背光通道失败");
    vTaskDelay(pdMS_TO_TICKS(10));
    uint32_t hz = ledc_get_freq(timer.speed_mode, timer.timer_num);
    uint32_t level = ledc_get_duty(timer.speed_mode, channel.channel);
    ESP_LOGI(TAG, "背光 GPIO%d，%lu Hz，10 位，亮度 %lu%%，Gamma 2.0，占空计数 %lu/1024",
             pin, (unsigned long)hz, (unsigned long)percent, (unsigned long)level);
    ESP_RETURN_ON_FALSE(hz == timer.freq_hz && level == duty, ESP_ERR_INVALID_STATE, TAG,
                        "背光 PWM 回读与配置不符");
    return ESP_OK;
}

static volatile uint32_t s_frames, s_first_us, s_last_us;

static bool IRAM_ATTR axs_frame_done(esp_lcd_panel_handle_t panel,
                                     esp_lcd_dpi_panel_event_data_t *event, void *ctx)
{
    const uint32_t now = (uint32_t)esp_timer_get_time();
    if (!s_frames) s_first_us = now;
    s_last_us = now;
    ++s_frames;
    return false;
}

static esp_err_t axs_check_refresh(esp_lcd_panel_handle_t dpi)
{
    // 启动时临时测帧，退出后交给视频或 LVGL 接管回调。
    esp_lcd_dpi_panel_event_callbacks_t callbacks = {.on_frame_buf_complete = axs_frame_done};
    s_frames = 0;
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(dpi, &callbacks, NULL),
                        TAG, "注册帧计数失败");
    vTaskDelay(pdMS_TO_TICKS(220));
    callbacks.on_frame_buf_complete = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(dpi, &callbacks, NULL),
                        TAG, "释放帧计数失败");
    const uint32_t elapsed = s_last_us - s_first_us;
    ESP_RETURN_ON_FALSE(s_frames >= 2 && elapsed, ESP_ERR_TIMEOUT, TAG, "未收到足够的 DPI 帧");
    ESP_LOGI(TAG, "DPI 完成 %lu 帧，间隔合计 %lu 微秒，刷新率 %.2f Hz",
             (unsigned long)s_frames, (unsigned long)elapsed, (s_frames - 1) * 1e6 / elapsed);
    return ESP_OK;
}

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
    ESP_RETURN_ON_ERROR(axs_create_panel(io, &lcd_dev_config, &panel), TAG, "新建 AXS15260 面板失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "面板初始化失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "开显示失败");

    // 必须使用底层 DPI 句柄统计帧完成事件，并交给公共显示层。
    esp_lcd_panel_handle_t dpi_panel = esp_lcd_axs15260_get_dpi_panel(panel);
    ESP_RETURN_ON_FALSE(dpi_panel, ESP_ERR_INVALID_STATE, TAG, "缺少底层 DPI 面板");
    ESP_RETURN_ON_ERROR(axs_check_refresh(dpi_panel), TAG, "检查面板扫描失败");
    ESP_RETURN_ON_ERROR(axs_start_backlight(pin_bl), TAG, "启动背光失败");
    *out_panel = dpi_panel;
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

static void axs_builtin_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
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

// 触摸读失败时释放按下状态，避免总线瞬时异常中断显示。
static void axs_cst826_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    esp_lcd_touch_handle_t touch = lv_indev_get_user_data(indev);
    esp_lcd_touch_point_data_t point = {0};
    uint8_t count = 0;
    data->state = LV_INDEV_STATE_RELEASED;
    if (esp_lcd_touch_read_data(touch) == ESP_OK &&
        esp_lcd_touch_get_data(touch, &point, &count, 1) == ESP_OK && count) {
        data->point.x = point.x;
        data->point.y = point.y;
        data->state = LV_INDEV_STATE_PRESSED;
    }
}

static void axs15260_touch_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                                  uint32_t h_res, uint32_t v_res)
{
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = TP_I2C_PORT, .sda_io_num = pins->sda, .scl_io_num = pins->scl,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_touch_handle_t touch = NULL;
    esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_CST826_CONFIG();
    io_cfg.scl_speed_hz = 400000;
    const esp_lcd_touch_config_t cfg = {
        .x_max = h_res, .y_max = v_res,
        // LCD 已复位，共用的 GPIO26 不能再次拉低。LVGL 按原生坐标做旋转。
        .rst_gpio_num = GPIO_NUM_NC, .int_gpio_num = GPIO_NUM_NC,
    };
    esp_err_t ret = i2c_new_master_bus(&bus_cfg, &bus);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "创建触摸总线失败，原因 %s", esp_err_to_name(ret));
        return;
    }
    ret = i2c_master_probe(bus, io_cfg.dev_addr, 50);
    if (ret == ESP_ERR_NOT_FOUND) {
        // 旧批次使用 0x3B 内置触摸，必须先释放 I2C0，再交给内置驱动创建。
        if (i2c_del_master_bus(bus) != ESP_OK) {
            ESP_LOGW(TAG, "释放触摸总线失败，跳过内置触摸");
            return;
        }
        ESP_LOGW(TAG, "CST826 在 0x15 无应答，尝试旧款 AXS15260 内置触摸 0x3B");
        axs_builtin_touch_attach(disp, pins, h_res, v_res);
        return;
    }
    if (ret == ESP_OK) ret = esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io);
    if (ret == ESP_OK) ret = esp_lcd_touch_new_i2c_cst826(io, &cfg, &touch);
    if (ret == ESP_OK) {
        lv_indev_t *indev = NULL;
        if (lvgl_port_lock(0)) {
            indev = lv_indev_create();
            if (indev) {
                lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
                lv_indev_set_display(indev, disp);
                lv_indev_set_user_data(indev, touch);
                lv_indev_set_read_cb(indev, axs_cst826_read);
            }
            lvgl_port_unlock();
        }
        if (indev) {
            ESP_LOGI(TAG, "CST826 已接入 LVGL，地址 0x%02X，%lu Hz，原生坐标 %lu×%lu",
                     io_cfg.dev_addr, (unsigned long)io_cfg.scl_speed_hz,
                     (unsigned long)h_res, (unsigned long)v_res);
            return;
        }
        ret = ESP_FAIL;
    }
    ESP_LOGW(TAG, "CST826 初始化失败，继续显示，原因 %s", esp_err_to_name(ret));
    if (touch) esp_lcd_touch_del(touch);
    if (io) esp_lcd_panel_io_del(io);
    i2c_del_master_bus(bus);
}

// ------------------------------------------------------------------
// 面板描述
// ------------------------------------------------------------------
const lcd_panel_desc_t lcd_panel_axs15260_6_2in = {
    .name = "AXS15260D 6.2in",
    .h_res = AXS15260_LCD_HOR_RES,
    .v_res = AXS15260_LCD_VER_RES,
    .color_format = LV_COLOR_FORMAT_RGB888,
    .init_rotation = LV_DISPLAY_ROTATION_90,
    .task_stack = 16384,
    .lcd_init = axs15260_lcd_init,
    .touch_attach = axs15260_touch_attach,
};
