/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp_log.h"
#include "app_usb.h"
#include "app_lcd.h"
#include "esp_timer.h"
#include "usb_frame.h"

static const char *TAG = "app_vendor";
static frame_t *current_frame = NULL;

//--------------------------------------------------------------------+
// Vendor 接收回调
//--------------------------------------------------------------------+

#define CONFIG_USB_VENDOR_RX_BUFSIZE  VENDOR_BUF_SIZE

// 显示帧类型
#define UDISP_TYPE_RGB565  0
#define UDISP_TYPE_RGB888  1
#define UDISP_TYPE_YUV420  2
#define UDISP_TYPE_JPG     3
#define UDISP_TYPE_END     0xff

typedef struct {
    uint16_t crc16;
    uint8_t  type;
    uint8_t cmd;
    uint16_t x;
    uint16_t y;
    uint16_t width;
    uint16_t height;
    uint32_t frame_id: 10;
    uint32_t payload_total: 22; // 补齐到 32 位对齐
} __attribute__((packed)) udisp_frame_header_t;

void transfer_task(void *pvParameter)
{
    (void)pvParameter;
    const esp_err_t ret = frame_allocate(6, CONFIG_USB_EXTEND_SCREEN_FRAME_LIMIT_B);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "USB 副屏帧缓冲池创建失败：原因=%s", esp_err_to_name(ret));
        vTaskDelete(NULL);
        return;
    }
    frame_t *usr_frame = NULL;
    while (1) {
        // 最新帧优先：积压的旧帧直接丢弃，保证显示内容始终跟手。
        usr_frame = frame_get_filled_latest();
        app_lcd_draw(usr_frame->data,  usr_frame->info.total, usr_frame->info.width, usr_frame->info.height);
        frame_return_empty(usr_frame);
    }
}

static bool buffer_skip(frame_info_t *frame_info, uint32_t len)
{
    if (frame_info->received + len >= frame_info->total) {
        return true;
    }
    frame_info->received += len;
    return false;
}

static bool start_skip_frame(frame_info_t *frame_info, uint32_t total, uint32_t received)
{
    memset(frame_info, 0, sizeof(*frame_info));
    frame_info->total = total;
    return !buffer_skip(frame_info, received);
}

static bool buffer_fill(frame_t *frame, uint8_t *buf, uint32_t len)
{
    if (0 == len) {
        return false;
    }

    if (frame_add_data(frame, buf, len) != ESP_OK) {
        ESP_LOGW(TAG, "丢弃副屏帧：负载溢出，总长度=%"PRIu32"，已接收=%"PRIu32"，本段=%"PRIu32,
                 frame->info.total, frame->info.received, len);
        frame_return_empty(frame);
        return true;
    }
    frame->info.received += len;

    if (frame->info.received >= frame->info.total) {
        frame_send_filled(frame);
        return true;
    }
    return false;
}

void tud_vendor_rx_cb(uint8_t itf, uint8_t const* buffer, uint16_t bufsize)
{
    static uint8_t rx_buf[CONFIG_USB_VENDOR_RX_BUFSIZE];
    static bool skip_frame = false;
    static frame_info_t skip_frame_info = {0};

    while (tud_vendor_n_available(itf)) {
        if (!current_frame && !skip_frame && tud_vendor_n_available(itf) < sizeof(udisp_frame_header_t)) {
            break;
        }

        int read_res = tud_vendor_n_read(itf, rx_buf, CONFIG_USB_VENDOR_RX_BUFSIZE);
        if (read_res > 0) {
            if (!current_frame && !skip_frame) {
                if (read_res < sizeof(udisp_frame_header_t)) {
                    ESP_LOGW(TAG, "丢弃副屏帧：帧头过短，长度=%d", read_res);
                    continue;
                }

                udisp_frame_header_t *pblt = (udisp_frame_header_t *)rx_buf;
                uint32_t first_payload_len = read_res - sizeof(udisp_frame_header_t);

                switch (pblt->type) {
                case UDISP_TYPE_RGB565:
                case UDISP_TYPE_RGB888:
                case UDISP_TYPE_YUV420:
                    ESP_LOGW(TAG, "丢弃副屏帧：不支持的帧类型=%u", pblt->type);
                    skip_frame = start_skip_frame(&skip_frame_info, pblt->payload_total, first_payload_len);
                    break;
                case UDISP_TYPE_JPG: {
                    if (pblt->x != 0 || pblt->y != 0 || pblt->width == 0 || pblt->height == 0 ||
                        pblt->width > CONFIG_USB_EXTEND_SCREEN_WIDTH ||
                        pblt->height > CONFIG_USB_EXTEND_SCREEN_HEIGHT) {
                        ESP_LOGW(TAG, "丢弃副屏帧：区域无效，x=%u y=%u 宽=%u 高=%u 上限=%dx%d",
                                 pblt->x, pblt->y, pblt->width, pblt->height,
                                 CONFIG_USB_EXTEND_SCREEN_WIDTH, CONFIG_USB_EXTEND_SCREEN_HEIGHT);
                        skip_frame = start_skip_frame(&skip_frame_info, pblt->payload_total, first_payload_len);
                        break;
                    }
                    if (pblt->payload_total == 0 || pblt->payload_total > CONFIG_USB_EXTEND_SCREEN_FRAME_LIMIT_B) {
                        ESP_LOGW(TAG, "丢弃副屏帧：负载长度=%"PRIu32"，上限=%u",
                                 (uint32_t)pblt->payload_total, CONFIG_USB_EXTEND_SCREEN_FRAME_LIMIT_B);
                        skip_frame = start_skip_frame(&skip_frame_info, pblt->payload_total, first_payload_len);
                        break;
                    }

                    static int fps_count = 0;
                    static int64_t start_time = 0;
                    if (start_time == 0) {
                        start_time = esp_timer_get_time();
                    }
                    fps_count++;
                    if (fps_count == 50) {
                        int64_t end_time = esp_timer_get_time();
                        ESP_LOGI(TAG, "USB 副屏输入帧率：%f FPS", 1000000.0 / ((end_time - start_time) / 50.0));
                        start_time = end_time;
                        fps_count = 0;
                    }

                    current_frame = frame_get_empty();
                    if (current_frame) {
                        current_frame->info.width = pblt->width;
                        current_frame->info.height = pblt->height;
                        current_frame->info.total = pblt->payload_total;
                        current_frame->info.received = 0;
                        ESP_LOGD(TAG, "接收副屏帧：读取=%d x=%d y=%d 宽=%d 高=%d 总长度=%"PRIu32" 解码字节=%d",
                                 read_res, pblt->x, pblt->y, pblt->width, pblt->height,
                                 current_frame->info.total,
                                 (pblt->width) * (pblt->height) * 2);
                        if (buffer_fill(current_frame, &rx_buf[sizeof(udisp_frame_header_t)], first_payload_len)) {
                            current_frame = NULL;
                        }
                    } else {
                        skip_frame = start_skip_frame(&skip_frame_info, pblt->payload_total, first_payload_len);
                        // 背压丢帧属正常流控（输入快于显示时必然发生），限频统计而非逐帧报错。
                        static int64_t drop_log_start_us = 0;
                        static uint32_t drop_count = 0;
                        drop_count++;
                        const int64_t now_us = esp_timer_get_time();
                        if (now_us - drop_log_start_us >= 1000000) {
                            ESP_LOGW(TAG, "副屏输入超出处理能力，最新帧优先丢弃：近1秒丢弃=%" PRIu32 " 帧",
                                     drop_count);
                            drop_count = 0;
                            drop_log_start_us = now_us;
                        }
                        // 让出调度，避免接收任务持续占用 CPU。
                        vTaskDelay(1 / portTICK_PERIOD_MS);
                    }
                    break;
                }
                case UDISP_TYPE_END:
                    break;
                default:
                    ESP_LOGE(TAG, "副屏帧命令无效：类型=%u", pblt->type);
                    break;
                }
            } else if (skip_frame) {
                if (buffer_skip(&skip_frame_info, read_res)) {
                    current_frame = NULL;
                    skip_frame = false;
                }
            } else {
                if (buffer_fill(current_frame, rx_buf, read_res)) {
                    current_frame = NULL;
                }
            }
        }
    }
}

esp_err_t app_vendor_init(void)
{
    xTaskCreatePinnedToCore(transfer_task, "transfer_task", 4096, NULL, CONFIG_VENDOR_TASK_PRIORITY, NULL, 1);
    return ESP_OK;
}
