/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <stdlib.h>
#include <stdatomic.h>
#include "esp_err.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_private/usb_phy.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "usb_frame.h"
#if CONFIG_SOC_JPEG_DECODE_SUPPORTED
#include "driver/jpeg_decode.h"
#endif

static QueueHandle_t empty_fb_queue = NULL;
static QueueHandle_t filled_fb_queue = NULL;
static const char *TAG = "usb_frame";
static frame_t *s_pool;
static int s_pool_count;
static atomic_uint s_dropped;

void frame_free_all(void)
{
    for (int i = 0; i < s_pool_count; ++i) free(s_pool[i].data);
    free(s_pool);
    s_pool = NULL;
    s_pool_count = 0;
    if (empty_fb_queue) vQueueDelete(empty_fb_queue);
    if (filled_fb_queue) vQueueDelete(filled_fb_queue);
    empty_fb_queue = NULL;
    filled_fb_queue = NULL;
}

esp_err_t frame_allocate(int nb_of_fb, size_t fb_size)
{
    ESP_RETURN_ON_FALSE(!s_pool && nb_of_fb >= 3 && fb_size > 0,
                        ESP_ERR_INVALID_ARG, TAG, "帧池参数无效或已初始化");
    s_pool = calloc(nb_of_fb, sizeof(*s_pool));
    if (!s_pool) return ESP_ERR_NO_MEM;
    s_pool_count = nb_of_fb;
    // 队列内传递帧缓冲指针。
    empty_fb_queue = xQueueCreate(nb_of_fb, sizeof(frame_t *));
    filled_fb_queue = xQueueCreate(nb_of_fb, sizeof(frame_t *));
    if (!empty_fb_queue || !filled_fb_queue) goto no_memory;
    for (int i = 0; i < nb_of_fb; i++) {
        // 分配帧控制块和 JPEG 输入缓冲。
        frame_t *this_fb = &s_pool[i];
#if CONFIG_SOC_JPEG_DECODE_SUPPORTED
        size_t malloc_size = 0;
        jpeg_decode_memory_alloc_cfg_t tx_mem_cfg = {
            .buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER,
        };
        uint8_t *this_data = (uint8_t*)jpeg_alloc_decoder_mem(fb_size, &tx_mem_cfg, &malloc_size);
#else
        uint8_t *this_data = (uint8_t *)heap_caps_aligned_alloc(16, fb_size, MALLOC_CAP_SPIRAM);
#endif
        if (!this_data) {
            goto no_memory;
        }

        // 初始化帧控制块。
        this_fb->data = this_data;
        this_fb->data_buffer_len = fb_size;
        this_fb->data_len = 0;

        // 放入空闲帧队列。
        const BaseType_t result = xQueueSend(empty_fb_queue, &this_fb, 0);
        assert(pdPASS == result);
    }
    return ESP_OK;
no_memory:
    frame_free_all();
    ESP_LOGE(TAG, "JPEG 帧池创建失败：数量=%d，单帧=%u字节", nb_of_fb, (unsigned)fb_size);
    return ESP_ERR_NO_MEM;
}

void frame_reset(frame_t *frame)
{
    assert(frame);
    frame->data_len = 0;
}

esp_err_t frame_return_empty(frame_t *frame)
{
    frame_reset(frame);
    BaseType_t result = xQueueSend(empty_fb_queue, &frame, 0);
    ESP_RETURN_ON_FALSE(result == pdPASS, ESP_ERR_NO_MEM, TAG, "空闲帧队列已满");
    return ESP_OK;
}

esp_err_t frame_send_filled(frame_t *frame)
{
    BaseType_t result = xQueueSend(filled_fb_queue, &frame, 0);
    if (result != pdPASS) frame_return_empty(frame);
    ESP_RETURN_ON_FALSE(result == pdPASS, ESP_ERR_NO_MEM, TAG, "已接收帧队列已满");
    return ESP_OK;
}

esp_err_t frame_add_data(frame_t *frame, const uint8_t *data, size_t data_len)
{
    ESP_RETURN_ON_FALSE(frame && data && data_len, ESP_ERR_INVALID_ARG, TAG, "追加帧数据参数无效");
    if (frame->data_len > frame->data_buffer_len ||
        data_len > frame->data_buffer_len - frame->data_len ||
        frame->data_len > frame->info.total || data_len > frame->info.total - frame->data_len) {
        ESP_LOGD(TAG, "帧缓冲溢出：容量=%u，已有=%u，新增=%u",
                 (unsigned)frame->data_buffer_len, (unsigned)frame->data_len,
                 (unsigned)data_len);
        return ESP_ERR_INVALID_SIZE;
    }

    memcpy(frame->data + frame->data_len, data, data_len);
    frame->data_len += data_len;
    return ESP_OK;
}

frame_t *frame_get_empty(void)
{
    frame_t *this_fb;
    if (xQueueReceive(empty_fb_queue, &this_fb, 0) == pdPASS) {
        return this_fb;
    } else if (xQueueReceive(filled_fb_queue, &this_fb, 0) == pdPASS) {
        // 只回收队列中的旧帧，不接触解码器正在使用的帧。
        atomic_fetch_add(&s_dropped, 1);
        frame_reset(this_fb);
        return this_fb;
    } else {
        return NULL;
    }
}

frame_t *frame_get_filled(void)
{
    frame_t *this_fb;
    if (xQueueReceive(filled_fb_queue, &this_fb, portMAX_DELAY) == pdPASS) {
        return this_fb;
    } else {
        return NULL;
    }
}

frame_t *frame_get_filled_latest(void)
{
    frame_t *newest = NULL;
    if (xQueueReceive(filled_fb_queue, &newest, portMAX_DELAY) != pdPASS) {
        return NULL;
    }
    // 最新帧优先：把排队中的旧帧直接归还，只消费最后一帧，避免延迟累积。
    frame_t *next = NULL;
    while (xQueueReceive(filled_fb_queue, &next, 0) == pdPASS) {
        frame_return_empty(newest);
        atomic_fetch_add(&s_dropped, 1);
        newest = next;
    }
    return newest;
}

void frame_discard_filled(void)
{
    frame_t *frame;
    if (!filled_fb_queue) return;
    while (xQueueReceive(filled_fb_queue, &frame, 0) == pdPASS) frame_return_empty(frame);
}

uint32_t frame_take_dropped_count(void)
{
    return atomic_exchange(&s_dropped, 0);
}
