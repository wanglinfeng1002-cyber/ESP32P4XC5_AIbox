/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_usb.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/queue.h"

#if CFG_TUD_HID
static const char *TAG = "usb_screen_hid";
static QueueHandle_t s_queue;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static hid_report_t s_desired, s_report;
static bool s_accept_reports;
// 以下发送状态只由 TinyUSB 任务及其回调操作。
static bool s_pending, s_inflight, s_sync_desired;
static int64_t s_sent_us, s_last_warning_us;

bool tinyusb_hid_touch_report(const hid_report_t *report)
{
    if (!s_queue || !report || report->report_id != REPORT_ID_TOUCH) return false;
    portENTER_CRITICAL(&s_lock);
    s_desired = *report;
    // 未连接时只保存实际状态；重连先发送抬起，再发送当前状态。
    const bool accepted = !s_accept_reports || xQueueSend(s_queue, report, 0) == pdTRUE;
    portEXIT_CRITICAL(&s_lock);
    return accepted;
}

void app_hid_reset(void)
{
    if (!s_queue) return;
    portENTER_CRITICAL(&s_lock);
    s_accept_reports = false;
    xQueueReset(s_queue);
    portEXIT_CRITICAL(&s_lock);
    s_pending = s_inflight = s_sync_desired = false;
}

void app_hid_poll(void)
{
    if (!s_queue) return;
    if (!tud_mounted() || tud_suspended()) {
        app_hid_reset();
        return;
    }
    portENTER_CRITICAL(&s_lock);
    if (!s_accept_reports) {
        s_accept_reports = true;
        s_report = (hid_report_t){.report_id = REPORT_ID_TOUCH};
        s_pending = true;
        s_sync_desired = true;
    }
    portEXIT_CRITICAL(&s_lock);

    const int64_t now = esp_timer_get_time();
    if (s_inflight) {
        if (now - s_sent_us < 100000) return;
        if (now - s_last_warning_us > 1000000) {
            ESP_LOGW(TAG, "HID 发送完成超时：等待端点可用后重试，保留抬起事件");
            s_last_warning_us = now;
        }
        if (!tud_hid_n_ready(0)) return;
        s_inflight = false;
    }
    if (!s_pending && s_sync_desired) {
        portENTER_CRITICAL(&s_lock);
        s_report = s_desired;
        // 这里建立新的状态基线，清理基线之前的事件，后续边沿仍按队列顺序发送。
        xQueueReset(s_queue);
        portEXIT_CRITICAL(&s_lock);
        s_pending = true;
        s_sync_desired = false;
    }
    if (!s_pending) s_pending = xQueueReceive(s_queue, &s_report, 0) == pdTRUE;
    if (s_pending && tud_hid_n_ready(0) &&
        tud_hid_n_report(0, REPORT_ID_TOUCH, &s_report.touch_report, sizeof(s_report.touch_report))) {
        s_inflight = true;
        s_sent_us = now;
    }
}

esp_err_t app_hid_init(void)
{
    if (s_queue) return ESP_ERR_INVALID_STATE;
    s_queue = xQueueCreate(10, sizeof(hid_report_t));
    if (!s_queue) return ESP_ERR_NO_MEM;
    s_desired = (hid_report_t){.report_id = REPORT_ID_TOUCH};
    app_hid_reset();
    ESP_LOGI(TAG, "HID 触摸已就绪：USB任务串行发送，失败重试，重连同步");
    return ESP_OK;
}

void app_hid_deinit(void)
{
    if (s_queue) vQueueDelete(s_queue);
    s_queue = NULL;
}

void tud_hid_report_complete_cb(uint8_t itf, uint8_t const *report, uint16_t len)
{
    if (itf == 0 && s_inflight && len && report[0] == REPORT_ID_TOUCH) {
        s_inflight = false;
        s_pending = false;
    }
}

void tud_hid_report_failed_cb(uint8_t itf, hid_report_type_t type,
                              uint8_t const *report, uint16_t len)
{
    (void)report; (void)len;
    if (itf == 0 && type == HID_REPORT_TYPE_INPUT) s_inflight = false;
}

uint16_t tud_hid_get_report_cb(uint8_t itf, uint8_t report_id, hid_report_type_t type,
                               uint8_t *buffer, uint16_t reqlen)
{
    (void)itf;
    if (type == HID_REPORT_TYPE_FEATURE && report_id == REPORT_ID_MAX_COUNT && reqlen >= 1) {
        buffer[0] = HID_TOUCH_MAX_POINTS;
        return 1;
    }
    return 0;
}

void tud_hid_set_report_cb(uint8_t itf, uint8_t report_id, hid_report_type_t type,
                           uint8_t const *buffer, uint16_t bufsize)
{
    (void)itf; (void)report_id; (void)type; (void)buffer; (void)bufsize;
}
#endif
