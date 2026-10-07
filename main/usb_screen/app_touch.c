/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * AXS15260 内置触摸 -> Windows HID 触摸屏。
 *
 * 关键约束（本板已验证的坑）：
 * 1. TP_RST 与 LCD_RST 共用 GPIO26，触摸驱动必须传 rst=-1，
 *    否则复位脉冲会把已初始化的面板打成黑屏。
 * 2. AXS15260 空闲时盲读 I2C 会返回指针漫游乱帧，必须 INT 事件驱动，
 *    空闲期绝不读 I2C。
 * 3. 触摸与 AXP2101 共享 I2C1（GPIO28/29），复用 main.c 已创建的总线。
 *
 * 防抖滤波状态机移植自已验证的 AXS15260 范例工程：
 * - 按下/抬起各需连续 2 帧确认（拦截拖动中偶发的空帧，避免拖动断裂）；
 * - ≤6px 抖动做 3:1 加权融合（低通去颤）；
 * - >80px 跳变需连续 2 帧确认（拦截指针漫游乱帧）。
 */

#include "app_touch.h"
#include "board_gpio_isr.h"

#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_lcd_touch_axs15260.h"
#include "panel_select.h"   // PANEL_NAME / 面板分辨率
#include "cst826_touch.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
// app_usb.h 引入 tusb.h（内部按正确顺序加载 tusb_config.h），勿直接包含 tusb_config.h。
#include "app_usb.h"

// 触摸芯片与面板绑定，但防抖滤波与 HID 上报是通用的。本文件的结构是：
//   面板相关 —— 后端创建 / 读一帧 / 面板坐标→Windows 坐标（下面的 #if 分叉）
//   面板无关 —— 滤波状态机、should_send_report、touch_task、HID 组包
// 新增面板只需在分叉里补三段，不要复制整套滤波逻辑。
#if CONFIG_APP_PANEL_JD9365TX_5_08IN
#include "jd9365tx_touch.h"
#endif

#if CFG_TUD_HID


static const char *TAG = "usb_screen_touch";

#define TOUCH_INT_GPIO        GPIO_NUM_27
#if CONFIG_APP_PANEL_ST7701_2_8IN
#define TOUCH_PANEL_H_RES     PANEL_H_RES
#define TOUCH_PANEL_V_RES     PANEL_V_RES
#elif CONFIG_APP_PANEL_JD9365TX_5_08IN
#define TOUCH_PANEL_H_RES     JD9365TX_TOUCH_H_RES   // 面板原生宽（触摸 X 范围）
#define TOUCH_PANEL_V_RES     JD9365TX_TOUCH_V_RES   // 面板原生高（触摸 Y 范围）
#else
#define TOUCH_PANEL_H_RES     AXS15260_TOUCH_H_RES
#define TOUCH_PANEL_V_RES     AXS15260_TOUCH_V_RES
#endif
#define TOUCH_PRESSED_POLL_MS 20      // 触摸会话期间的跟踪采样周期

// 滤波参数与范例工程一致。
#define TOUCH_FILTER_PRESS_CONFIRM_CNT    2
#define TOUCH_FILTER_RELEASE_CONFIRM_CNT  2
#define TOUCH_FILTER_JITTER_PIXELS        6
#define TOUCH_FILTER_JUMP_PIXELS          80
#define TOUCH_FILTER_RELOCATE_CONFIRM_CNT 2

typedef struct {
    uint16_t x;
    uint16_t y;
    uint16_t size;
    uint8_t id;
    bool valid;
} touch_sample_t;

typedef struct {
    bool stable_pressed;
    bool last_report_pressed;
    uint8_t press_confirm_cnt;
    uint8_t release_confirm_cnt;
    uint8_t relocate_confirm_cnt;
    touch_sample_t stable_sample;
    touch_sample_t press_candidate;
    touch_sample_t relocate_candidate;
    touch_sample_t last_report_sample;
} touch_filter_state_t;

// In-Cell 触摸不上报接触面积，HID 报文的 width/height 用一个固定值
#define TOUCH_DEFAULT_SIZE    8

#if !CONFIG_APP_PANEL_JD9365TX_5_08IN && !CONFIG_APP_PANEL_ST7701_2_8IN
static axs15260_touch_handle_t s_tp = NULL;
#endif
static TaskHandle_t s_touch_task = NULL;
static touch_filter_state_t s_filter;

// 面板竖屏坐标 -> Windows 横屏坐标，与显示路径 PPA ANGLE_90 旋转互逆。
// 面板原生坐标 → Windows 坐标，必须与显示侧的 PPA 旋转互逆。
static inline void panel_to_windows(uint16_t px, uint16_t py,
                                    uint16_t *wx, uint16_t *wy)
{
#if CONFIG_APP_PANEL_JD9365TX_5_08IN || CONFIG_APP_PANEL_ST7701_2_8IN
    // 方屏显示不旋转，触摸坐标也直通。
    *wx = px;
    *wy = py;
#else
    // 6.2 寸显示走 PPA ANGLE_90，触摸取其逆变换
    *wx = (uint16_t)(TOUCH_PANEL_V_RES - 1U - py);
    *wy = px;
#endif
}

static inline uint16_t abs_delta(uint16_t a, uint16_t b)
{
    return (a > b) ? (uint16_t)(a - b) : (uint16_t)(b - a);
}

static bool samples_near(const touch_sample_t *lhs, const touch_sample_t *rhs,
                         uint16_t threshold)
{
    return abs_delta(lhs->x, rhs->x) <= threshold &&
           abs_delta(lhs->y, rhs->y) <= threshold;
}

static void sample_blend(touch_sample_t *dst, const touch_sample_t *src,
                         uint8_t sample_count)
{
    if (sample_count <= 1) {
        *dst = *src;
        return;
    }
    dst->x = (uint16_t)(((uint32_t)dst->x * (sample_count - 1U) + src->x) /
                        sample_count);
    dst->y = (uint16_t)(((uint32_t)dst->y * (sample_count - 1U) + src->y) /
                        sample_count);
    dst->size = (uint16_t)(((uint32_t)dst->size * (sample_count - 1U) +
                            src->size) / sample_count);
    dst->id = src->id;
    dst->valid = src->valid;
}

/**
 * 防抖状态机：raw 为 NULL 表示本帧无触点。
 * 返回 true 表示 filtered/pressed 结果可信（可用于上报）。
 */
static bool filter_process(const touch_sample_t *raw,
                           touch_sample_t *filtered, bool *pressed)
{
    touch_filter_state_t *st = &s_filter;

    if (!st->stable_pressed) {
        st->release_confirm_cnt = 0;
        st->relocate_confirm_cnt = 0;

        if (raw == NULL) {
            st->press_confirm_cnt = 0;
            st->press_candidate.valid = false;
            *pressed = false;
            return true;
        }

        // 按下确认：候选点需连续多帧且相互接近。
        if (!st->press_candidate.valid ||
            !samples_near(&st->press_candidate, raw, TOUCH_FILTER_JITTER_PIXELS)) {
            st->press_candidate = *raw;
            st->press_confirm_cnt = 1;
            *pressed = false;
            return false;
        }

        if (st->press_confirm_cnt < UINT8_MAX) {
            st->press_confirm_cnt++;
        }
        sample_blend(&st->press_candidate, raw, st->press_confirm_cnt);
        if (st->press_confirm_cnt < TOUCH_FILTER_PRESS_CONFIRM_CNT) {
            *pressed = false;
            return false;
        }

        st->stable_pressed = true;
        st->press_confirm_cnt = 0;
        st->stable_sample = st->press_candidate;
        st->press_candidate.valid = false;
        *filtered = st->stable_sample;
        *pressed = true;
        return true;
    }

    if (raw == NULL) {
        // 抬起确认：拖动中偶发空帧不立即断触。
        st->press_confirm_cnt = 0;
        st->relocate_confirm_cnt = 0;
        st->relocate_candidate.valid = false;

        if (st->release_confirm_cnt < UINT8_MAX) {
            st->release_confirm_cnt++;
        }
        if (st->release_confirm_cnt < TOUCH_FILTER_RELEASE_CONFIRM_CNT) {
            *pressed = true;
            *filtered = st->stable_sample;
            return false;
        }

        st->stable_pressed = false;
        st->release_confirm_cnt = 0;
        *pressed = false;
        return true;
    }

    st->release_confirm_cnt = 0;
    st->press_confirm_cnt = 0;

    // 小幅抖动：加权融合平滑。
    if (samples_near(&st->stable_sample, raw, TOUCH_FILTER_JITTER_PIXELS)) {
        sample_blend(&st->stable_sample, raw, 4);
        *filtered = st->stable_sample;
        *pressed = true;
        return true;
    }

    // 正常滑动幅度：直接跟随。
    if (samples_near(&st->stable_sample, raw, TOUCH_FILTER_JUMP_PIXELS)) {
        st->stable_sample = *raw;
        st->relocate_confirm_cnt = 0;
        st->relocate_candidate.valid = false;
        *filtered = st->stable_sample;
        *pressed = true;
        return true;
    }

    // 大跳变：需连续确认，拦截乱飘帧。
    if (!st->relocate_candidate.valid ||
        !samples_near(&st->relocate_candidate, raw, TOUCH_FILTER_JITTER_PIXELS)) {
        st->relocate_candidate = *raw;
        st->relocate_confirm_cnt = 1;
        *pressed = true;
        *filtered = st->stable_sample;
        return false;
    }

    if (st->relocate_confirm_cnt < UINT8_MAX) {
        st->relocate_confirm_cnt++;
    }
    sample_blend(&st->relocate_candidate, raw, st->relocate_confirm_cnt);
    if (st->relocate_confirm_cnt < TOUCH_FILTER_RELOCATE_CONFIRM_CNT) {
        *pressed = true;
        *filtered = st->stable_sample;
        return false;
    }

    st->stable_sample = st->relocate_candidate;
    st->relocate_confirm_cnt = 0;
    st->relocate_candidate.valid = false;
    *filtered = st->stable_sample;
    *pressed = true;
    return true;
}

static bool should_send_report(bool pressed, const touch_sample_t *sample)
{
    touch_filter_state_t *st = &s_filter;
    if (pressed != st->last_report_pressed) {
        return true;
    }
    if (!pressed || !st->last_report_sample.valid) {
        return false;
    }
    return sample->x != st->last_report_sample.x ||
           sample->y != st->last_report_sample.y ||
           sample->id != st->last_report_sample.id;
}

static void record_report(bool pressed, const touch_sample_t *sample)
{
    s_filter.last_report_pressed = pressed;
    if (pressed && sample != NULL) {
        s_filter.last_report_sample = *sample;
    } else {
        s_filter.last_report_sample.valid = false;
    }
}

#if !CONFIG_APP_PANEL_ST7701_2_8IN
static void notify_touch_task(void)
{
    BaseType_t woken = pdFALSE;
    if (s_touch_task) {
        vTaskNotifyGiveFromISR(s_touch_task, &woken);
    }
    portYIELD_FROM_ISR(woken);
}

#if CONFIG_APP_PANEL_JD9365TX_5_08IN
static void touch_int_cb(void *user_data)
{
    (void)user_data;
    notify_touch_task();
}
#else
static void touch_int_cb(axs15260_touch_handle_t handle, void *user_data)
{
    (void)handle;
    (void)user_data;
    notify_touch_task();
}
#endif

#endif // 非轮询触摸后端

static void send_touch_report(bool pressed, const touch_sample_t *sample)
{
    hid_report_t report = {0};
    report.report_id = REPORT_ID_TOUCH;
    if (pressed && sample != NULL) {
        uint16_t wx = 0;
        uint16_t wy = 0;
        panel_to_windows(sample->x, sample->y, &wx, &wy);
        report.touch_report.cnt = 1;
        report.touch_report.data[0].press_down = 1;
        report.touch_report.data[0].index = sample->id;
        report.touch_report.data[0].x = wx;
        report.touch_report.data[0].y = wy;
        report.touch_report.data[0].width = sample->size;
        report.touch_report.data[0].height = sample->size;
    }
    // 队列满时保留当前边沿并重试，不把未入队的抬起记录为已发送。
    // USB 断开/挂起时发送层会接受状态快照，因此不会无限堵在离线队列。
    while (!tinyusb_hid_touch_report(&report)) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

static void touch_task(void *arg)
{
    (void)arg;
    int64_t read_error_since = 0;
    int64_t last_read_error_log = 0;

    while (1) {
        // 会话期（已按下或按下候选确认中）以固定周期跟踪；
        // 真空闲只等 INT，绝不盲读 I2C（避免指针漫游乱帧）。
        const bool session_active =
            s_filter.stable_pressed || s_filter.press_candidate.valid;
#if CONFIG_APP_PANEL_ST7701_2_8IN
        // 已验证的 CST826 分支采用轮询，避免依赖 GPIO27 中断极性。
        vTaskDelay(pdMS_TO_TICKS(TOUCH_PRESSED_POLL_MS));
#else
        const TickType_t wait = session_active
                                    ? pdMS_TO_TICKS(TOUCH_PRESSED_POLL_MS)
                                    : portMAX_DELAY;
        const uint32_t notified = ulTaskNotifyTake(pdTRUE, wait);
        if (!notified && !session_active) {
            continue;
        }
#endif

        touch_sample_t raw = {0};
        bool raw_valid = false;
#if CONFIG_APP_PANEL_ST7701_2_8IN
        uint16_t px = 0, py = 0;
        bool pressed_now = false;
        esp_err_t read_ret = cst826_touch_read(&px, &py, &pressed_now);
        if (read_ret == ESP_OK && pressed_now) {
            raw = (touch_sample_t){ .x = px, .y = py, .size = TOUCH_DEFAULT_SIZE,
                                    .id = 0, .valid = true };
            raw_valid = true;
        }
#elif CONFIG_APP_PANEL_JD9365TX_5_08IN
        uint16_t px = 0, py = 0;
        bool pressed_now = false;
        esp_err_t read_ret = jd9365tx_touch_read(&px, &py, &pressed_now);
        if (read_ret == ESP_OK && pressed_now && px < TOUCH_PANEL_H_RES && py < TOUCH_PANEL_V_RES) {
            raw.x = px;
            raw.y = py;
            raw.size = TOUCH_DEFAULT_SIZE;   // In-Cell 不上报接触面积
            raw.id = 0;
            raw.valid = true;
            raw_valid = true;
        }
#else
        axs15260_touch_data_t data = {0};
        esp_err_t read_ret = axs15260_touch_read(s_tp, &data);
        if (read_ret == ESP_OK && data.point_num > 0) {
            const axs15260_touch_point_t *pt = &data.points[0];
            if (pt->x < TOUCH_PANEL_H_RES && pt->y < TOUCH_PANEL_V_RES) {
                raw.x = pt->x;
                raw.y = pt->y;
                raw.size = pt->area ? pt->area : pt->weight;
                raw.id = pt->id;
                raw.valid = true;
                raw_valid = true;
            }
        }
#endif

        if (read_ret != ESP_OK) {
            const int64_t now = esp_timer_get_time();
            if (!read_error_since) read_error_since = now;
            if (now - read_error_since >= 200000) {
                if (session_active) {
                    send_touch_report(false, NULL);
                    memset(&s_filter, 0, sizeof(s_filter));
                }
                // 空闲轮询也必须报告持续故障，防止之前的触摸事件掩盖后续掉线。
                if (!last_read_error_log || now - last_read_error_log >= 5000000) {
                    ESP_LOGW(TAG, "触摸读取持续失败：已解除按下状态或保持空闲，等待通信恢复，原因=%s",
                             esp_err_to_name(read_ret));
                    last_read_error_log = now;
                }
            }
            continue;
        }
        read_error_since = 0;
        last_read_error_log = 0;

        touch_sample_t filtered = {0};
        bool pressed = false;
        const bool ready = filter_process(raw_valid ? &raw : NULL,
                                          &filtered, &pressed);
        if (!ready) {
            continue;
        }

        if (should_send_report(pressed, &filtered)) {
            if (pressed != s_filter.last_report_pressed) {
                if (pressed) {
                    ESP_LOGI(TAG, "触摸按下：面板(%u,%u)", filtered.x, filtered.y);
                } else {
                    ESP_LOGI(TAG, "触摸抬起");
                }
            }
            send_touch_report(pressed, pressed ? &filtered : NULL);
            record_report(pressed, pressed ? &filtered : NULL);
        }
    }
}

esp_err_t app_touch_init(i2c_master_bus_handle_t i2c_bus)
{
    ESP_RETURN_ON_FALSE(i2c_bus != NULL, ESP_ERR_INVALID_ARG, TAG,
                        "I2C 总线句柄为空");

#if CONFIG_APP_PANEL_ST7701_2_8IN
    ESP_RETURN_ON_ERROR(cst826_touch_init(i2c_bus), TAG, "创建 CST826 触摸驱动失败");
#elif CONFIG_APP_PANEL_JD9365TX_5_08IN
    // 复用 AXP2101 所在的 I2C1；复位线与 LCD 共用，由面板初始化统一处理
    ESP_RETURN_ON_ERROR(jd9365tx_touch_new(i2c_bus, TOUCH_INT_GPIO), TAG,
                        "创建 JD9365TX In-Cell 触摸驱动失败");
#else
    ESP_RETURN_ON_ERROR(board_gpio_isr_ensure(), TAG, "初始化共享触摸中断服务失败");
    const axs15260_touch_config_t cfg = {
        .i2c_bus = i2c_bus,          // 复用 AXP2101 所在的 I2C1
        .rst_gpio = GPIO_NUM_NC,     // 共享复位线，绝不能由触摸驱动脉冲
        .int_gpio = TOUCH_INT_GPIO,
        .x_max = TOUCH_PANEL_H_RES,
        .y_max = TOUCH_PANEL_V_RES,
        .isr_service_installed = true,
    };
    ESP_RETURN_ON_ERROR(axs15260_touch_new(&cfg, &s_tp), TAG,
                        "创建 AXS15260 触摸驱动失败");
#endif

    memset(&s_filter, 0, sizeof(s_filter));

    ESP_RETURN_ON_FALSE(
        xTaskCreatePinnedToCore(touch_task, "usb_touch", 4096, NULL,
                                CONFIG_USB_TASK_PRIORITY, &s_touch_task, 1) == pdPASS,
        ESP_ERR_NO_MEM, TAG, "创建触摸任务失败");

#if CONFIG_APP_PANEL_ST7701_2_8IN
    // 触摸任务已采用轮询，无需注册 GPIO 中断。
#elif CONFIG_APP_PANEL_JD9365TX_5_08IN
    ESP_RETURN_ON_ERROR(jd9365tx_touch_register_cb(touch_int_cb, NULL),
                        TAG, "注册触摸中断回调失败");
#else
    ESP_RETURN_ON_ERROR(axs15260_touch_register_cb(s_tp, touch_int_cb, NULL),
                        TAG, "注册触摸中断回调失败");
#endif

    ESP_LOGI(TAG, "触摸已接入 HID（" PANEL_NAME "，带防抖滤波）：INT=GPIO%d，面板=%dx%d -> Windows=%dx%d",
             TOUCH_INT_GPIO, TOUCH_PANEL_H_RES, TOUCH_PANEL_V_RES,
             CONFIG_USB_EXTEND_SCREEN_WIDTH, CONFIG_USB_EXTEND_SCREEN_HEIGHT);
    return ESP_OK;
}

#endif // CFG_TUD_HID
