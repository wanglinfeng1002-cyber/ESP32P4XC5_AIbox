/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include <inttypes.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "app_usb.h"
#include "app_lcd.h"
#include "usb_frame.h"
#include "frame_stream.h"

static const char *TAG = "app_vendor";
static frame_stream_t s_stream;
static frame_t *s_current;
static TaskHandle_t s_transfer_task;
static uint32_t s_session;
static int64_t s_last_rx_us, s_stats_us;
static uint32_t s_frames, s_bytes, s_peak_bytes, s_dropped, s_timeouts;

static void transfer_task(void *arg)
{
    (void)arg;
    while (1) {
        frame_t *frame = frame_get_filled_latest();
        if (!frame) continue;
        app_lcd_draw(frame->data, frame->info.total, frame->info.width,
                     frame->info.height, frame->info.session, frame->info.received_us);
        frame_return_empty(frame);
    }
}

static void begin_frame(void *ctx, const frame_stream_header_t *header)
{
    (void)ctx;
    if (header->type != 3) {
        s_dropped++;
        return;
    }
    s_current = frame_get_empty();
    if (!s_current) {
        s_dropped++;
        return;
    }
    s_current->info = (frame_info_t) {
        .width = header->width, .height = header->height,
        .total = header->total, .session = s_session,
    };
}

static void receive_data(void *ctx, const uint8_t *data, size_t length)
{
    (void)ctx;
    if (s_current && frame_add_data(s_current, data, length) != ESP_OK) {
        frame_return_empty(s_current);
        s_current = NULL;
        s_dropped++;
    }
}

static void end_frame(void *ctx)
{
    (void)ctx;
    if (!s_current) return;
    // SOI 校验防止失步后误把普通负载当作 JPEG；详细尺寸在解码前再次校验。
    if (s_current->data_len != s_current->info.total || s_current->data_len < 4 ||
        s_current->data[0] != 0xff || s_current->data[1] != 0xd8) {
        frame_return_empty(s_current);
        s_dropped++;
    } else {
        s_current->info.received_us = esp_timer_get_time();
        s_frames++;
        s_bytes += s_current->info.total;
        if (s_current->info.total > s_peak_bytes) s_peak_bytes = s_current->info.total;
        if (frame_send_filled(s_current) != ESP_OK) s_dropped++;
    }
    s_current = NULL;
}

// 只由 TinyUSB 设备任务调用，和接收回调串行，无需跨任务修改解析器。
void app_vendor_reset(void)
{
    if (s_current) frame_return_empty(s_current);
    s_current = NULL;
    frame_stream_reset(&s_stream);
    app_lcd_set_session(++s_session);
    frame_discard_filled();
    s_last_rx_us = 0;
}

void app_vendor_poll(void)
{
    const int64_t now = esp_timer_get_time();
    if (frame_stream_pending(&s_stream) && s_last_rx_us && now - s_last_rx_us > 500000) {
        s_timeouts++;
        app_vendor_reset();
    }
    if (now - s_stats_us >= 5000000) {
        const uint32_t old_dropped = frame_take_dropped_count();
        if (s_frames || s_dropped || old_dropped || s_timeouts || s_stream.rejected_headers) {
            ESP_LOGI(TAG, "USB接收统计：完整帧=%.1f帧/秒，流量=%.2fMB/秒，最大JPEG=%" PRIu32
                     "字节，丢弃=%" PRIu32 "，回收旧帧=%" PRIu32 "，超时=%" PRIu32 "，失步字节=%" PRIu32,
                     s_frames * 1000000.0 / (now - s_stats_us),
                     (double)s_bytes / (now - s_stats_us), s_peak_bytes,
                     s_dropped, old_dropped, s_timeouts, s_stream.rejected_headers);
        }
        s_stats_us = now;
        s_frames = s_bytes = s_peak_bytes = s_dropped = s_timeouts = 0;
        s_stream.rejected_headers = 0;
    }
}

void tud_vendor_rx_cb(uint8_t itf, uint8_t const *buffer, uint16_t bufsize)
{
    (void)buffer;
    (void)bufsize;
    uint8_t rx_buf[VENDOR_BUF_SIZE];
    // 有界消费，避免持续流量占住 TinyUSB 任务，使 HID/MSC/超时检查饥饿。
    uint32_t budget = tud_vendor_n_available(itf);
    while (budget) {
        uint32_t count = budget < sizeof(rx_buf) ? budget : sizeof(rx_buf);
        count = tud_vendor_n_read(itf, rx_buf, count);
        if (!count) break;
        s_last_rx_us = esp_timer_get_time();
        frame_stream_feed(&s_stream, rx_buf, count);
        budget -= count;
    }
}

void app_vendor_deinit(void)
{
    if (s_transfer_task) vTaskDelete(s_transfer_task);
    s_transfer_task = NULL;
    s_current = NULL;
    frame_free_all();
}

esp_err_t app_vendor_init(void)
{
    if (s_transfer_task) return ESP_ERR_INVALID_STATE;
    // 枚举之前同步完成帧池分配，避免 USB 回调访问尚未创建的队列。
    esp_err_t ret = frame_allocate(CONFIG_USB_EXTEND_SCREEN_BUFFER_COUNT,
                                   CONFIG_USB_EXTEND_SCREEN_FRAME_LIMIT_B);
    if (ret != ESP_OK) return ret;
    const frame_stream_callbacks_t callbacks = {
        .begin = begin_frame, .data = receive_data, .end = end_frame,
    };
    frame_stream_init(&s_stream, CONFIG_USB_EXTEND_SCREEN_WIDTH,
                      CONFIG_USB_EXTEND_SCREEN_HEIGHT,
                      CONFIG_USB_EXTEND_SCREEN_FRAME_LIMIT_B, callbacks, NULL);
    s_stats_us = esp_timer_get_time();
    app_vendor_reset();
    if (xTaskCreatePinnedToCore(transfer_task, "usb_decode", 4096, NULL,
                               CONFIG_VENDOR_TASK_PRIORITY, &s_transfer_task, 1) != pdPASS) {
        app_vendor_deinit();
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "副屏接收已就绪：帧池=%d个，单帧上限=%d字节",
             CONFIG_USB_EXTEND_SCREEN_BUFFER_COUNT, CONFIG_USB_EXTEND_SCREEN_FRAME_LIMIT_B);
    return ESP_OK;
}
