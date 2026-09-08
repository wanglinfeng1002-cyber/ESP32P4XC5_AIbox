/**
 * @file usb_frame.c
 * @brief USB JPEG 帧缓冲队列
 */

#include "usb_frame.h"

#include <assert.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "driver/jpeg_decode.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

static const char *TAG = "usb_frame";
static QueueHandle_t s_empty_fb_queue = NULL;
static QueueHandle_t s_filled_fb_queue = NULL;

static void frame_free_one(frame_t *frame)
{
    if (!frame) {
        return;
    }
    if (frame->data) {
        free(frame->data);
        frame->data = NULL;
    }
    free(frame);
}

static void frame_release_queues(void)
{
    frame_t *frame = NULL;
    if (s_empty_fb_queue) {
        while (xQueueReceive(s_empty_fb_queue, &frame, 0) == pdPASS) {
            frame_free_one(frame);
        }
        vQueueDelete(s_empty_fb_queue);
        s_empty_fb_queue = NULL;
    }
    if (s_filled_fb_queue) {
        while (xQueueReceive(s_filled_fb_queue, &frame, 0) == pdPASS) {
            frame_free_one(frame);
        }
        vQueueDelete(s_filled_fb_queue);
        s_filled_fb_queue = NULL;
    }
}

esp_err_t frame_allocate(int nb_of_fb, size_t fb_size)
{
    frame_release_queues();

    s_empty_fb_queue = xQueueCreate(nb_of_fb, sizeof(frame_t *));
    if (!s_empty_fb_queue) {
        ESP_LOGE(TAG, "❌ 空帧队列创建失败");
        return ESP_ERR_NO_MEM;
    }

    s_filled_fb_queue = xQueueCreate(nb_of_fb, sizeof(frame_t *));
    if (!s_filled_fb_queue) {
        ESP_LOGE(TAG, "❌ 满帧队列创建失败");
        frame_release_queues();
        return ESP_ERR_NO_MEM;
    }

    for (int i = 0; i < nb_of_fb; i++) {
        frame_t *frame = calloc(1, sizeof(frame_t));
        if (!frame) {
            ESP_LOGE(TAG, "❌ 帧结构申请失败");
            frame_release_queues();
            return ESP_ERR_NO_MEM;
        }

        size_t malloc_size = 0;
        jpeg_decode_memory_alloc_cfg_t mem_cfg = {
            .buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER,
        };
        frame->data = jpeg_alloc_decoder_mem(fb_size, &mem_cfg, &malloc_size);
        if (!frame->data) {
            free(frame);
            ESP_LOGE(TAG, "❌ JPEG 输入缓冲区申请失败: %u", (unsigned)fb_size);
            frame_release_queues();
            return ESP_ERR_NO_MEM;
        }

        frame->data_buffer_len = malloc_size;
        BaseType_t result = xQueueSend(s_empty_fb_queue, &frame, 0);
        assert(result == pdPASS);
    }

    ESP_LOGI(TAG, "✅ USB 帧队列已创建，帧数=%d，单帧上限=%u", nb_of_fb, (unsigned)fb_size);
    return ESP_OK;
}

void frame_reset(frame_t *frame)
{
    assert(frame);
    frame->data_len = 0;
    frame->info.received = 0;
}

esp_err_t frame_return_empty(frame_t *frame)
{
    frame_reset(frame);
    BaseType_t result = xQueueSend(s_empty_fb_queue, &frame, 0);
    ESP_RETURN_ON_FALSE(result == pdPASS, ESP_ERR_NO_MEM, TAG, "❌ 空帧回收失败");
    return ESP_OK;
}

esp_err_t frame_send_filled(frame_t *frame)
{
    BaseType_t result = xQueueSend(s_filled_fb_queue, &frame, 0);
    ESP_RETURN_ON_FALSE(result == pdPASS, ESP_ERR_NO_MEM, TAG, "❌ 满帧发送失败");
    return ESP_OK;
}

esp_err_t frame_add_data(frame_t *frame, const uint8_t *data, size_t data_len)
{
    ESP_RETURN_ON_FALSE(frame && data && data_len, ESP_ERR_INVALID_ARG, TAG, "❌ 帧写入参数无效");
    ESP_RETURN_ON_FALSE(frame->data_len + data_len <= frame->data_buffer_len,
                        ESP_ERR_INVALID_SIZE, TAG, "⚠️ 帧缓冲区溢出");

    memcpy(frame->data + frame->data_len, data, data_len);
    frame->data_len += data_len;
    return ESP_OK;
}

frame_t *frame_get_empty(void)
{
    frame_t *frame = NULL;
    if (xQueueReceive(s_empty_fb_queue, &frame, 0) == pdPASS) {
        return frame;
    }
    return NULL;
}

frame_t *frame_get_filled(void)
{
    frame_t *frame = NULL;
    if (xQueueReceive(s_filled_fb_queue, &frame, portMAX_DELAY) == pdPASS) {
        return frame;
    }
    return NULL;
}

frame_t *frame_get_latest_filled_timeout(uint32_t timeout_ms)
{
    frame_t *latest = NULL;
    TickType_t ticks = pdMS_TO_TICKS(timeout_ms);
    if (xQueueReceive(s_filled_fb_queue, &latest, ticks) != pdPASS) {
        return NULL;
    }

    uint32_t dropped = 0;
    frame_t *stale = NULL;
    while (xQueueReceive(s_filled_fb_queue, &stale, 0) == pdPASS) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(frame_return_empty(latest));
        latest = stale;
        dropped++;
    }

    if (dropped > 0) {
        static uint32_t s_total_dropped = 0;
        s_total_dropped += dropped;
        if ((s_total_dropped % 100) < dropped) {
            ESP_LOGI(TAG, "📊 已丢弃 %" PRIu32 " 个旧完整帧，优先显示最新画面",
                     s_total_dropped);
        }
    }

    return latest;
}

frame_t *frame_get_latest_filled(void)
{
    frame_t *latest = frame_get_filled();
    if (!latest) {
        return NULL;
    }

    uint32_t dropped = 0;
    frame_t *stale = NULL;
    while (xQueueReceive(s_filled_fb_queue, &stale, 0) == pdPASS) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(frame_return_empty(latest));
        latest = stale;
        dropped++;
    }

    if (dropped > 0) {
        static uint32_t s_total_dropped = 0;
        s_total_dropped += dropped;
        if ((s_total_dropped % 100) < dropped) {
            ESP_LOGI(TAG, "📊 已丢弃 %" PRIu32 " 个旧完整帧，优先显示最新画面", s_total_dropped);
        }
    }

    return latest;
}
