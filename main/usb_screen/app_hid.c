/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * HID 触摸报文发送层：队列 + 发送任务，移植自官方 usb_extend_screen 示例。
 */

#include "app_usb.h"
#include "esp_log.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "tusb.h"
#include "device/usbd.h"
#include "tusb_config.h"
#include "usb_descriptors.h"

#if CFG_TUD_HID

static const char *TAG = "usb_screen_hid";

static TaskHandle_t s_hid_task = NULL;
static QueueHandle_t s_hid_queue = NULL;

void tinyusb_hid_touch_report(const hid_report_t *report)
{
    if (s_hid_queue == NULL) {
        return;
    }
    if (tud_suspended()) {
        // host 挂起时用远程唤醒代替发送。
        tud_remote_wakeup();
        return;
    }
    xQueueSend(s_hid_queue, report, 0);
}

static void hid_send_task(void *arg)
{
    (void)arg;
    hid_report_t report;
    while (1) {
        if (xQueueReceive(s_hid_queue, &report, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (tud_suspended()) {
            tud_remote_wakeup();
            xQueueReset(s_hid_queue);
            continue;
        }
        if (report.report_id != REPORT_ID_TOUCH) {
            continue;
        }
        tud_hid_n_report(0, REPORT_ID_TOUCH, &report.touch_report,
                         sizeof(report.touch_report));
        // 等发送完成回调再取下一条，避免覆盖未发出的报文。
        if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100))) {
            ESP_LOGW(TAG, "HID 触摸报文发送超时");
        }
    }
}

esp_err_t app_hid_init(void)
{
    if (s_hid_queue != NULL) {
        return ESP_OK;
    }
    s_hid_queue = xQueueCreate(10, sizeof(hid_report_t));
    ESP_RETURN_ON_FALSE(s_hid_queue != NULL, ESP_ERR_NO_MEM, TAG,
                        "创建 HID 报文队列失败");
    ESP_RETURN_ON_FALSE(
        xTaskCreatePinnedToCore(hid_send_task, "usb_hid", 4096, NULL,
                                CONFIG_USB_TASK_PRIORITY, &s_hid_task, 1) == pdPASS,
        ESP_ERR_NO_MEM, TAG, "创建 HID 发送任务失败");
    xTaskNotifyGive(s_hid_task);
    ESP_LOGI(TAG, "HID 触摸报文层已就绪");
    return ESP_OK;
}

/************************** TinyUSB HID 回调 **************************/

void tud_hid_report_complete_cb(uint8_t itf, uint8_t const *report, uint16_t len)
{
    (void)itf;
    (void)report;
    (void)len;
    if (s_hid_task) {
        xTaskNotifyGive(s_hid_task);
    }
}

uint16_t tud_hid_get_report_cb(uint8_t itf, uint8_t report_id,
                               hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen)
{
    (void)itf;
    (void)report_type;
    (void)reqlen;
    if (report_id == REPORT_ID_MAX_COUNT) {
        buffer[0] = HID_TOUCH_MAX_POINTS;
        return 1;
    }
    return 0;
}

void tud_hid_set_report_cb(uint8_t itf, uint8_t report_id,
                           hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize)
{
    (void)itf;
    (void)report_id;
    (void)report_type;
    (void)buffer;
    (void)bufsize;
}

#endif // CFG_TUD_HID
