/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t width;
    uint16_t height;
    uint32_t received;
    uint32_t total;
    uint32_t session;
    int64_t received_us;
} frame_info_t;

typedef struct {
    size_t data_buffer_len;                   /**< Max data length supported by this frame buffer*/
    size_t data_len;                          /**< Data length of currently store frame */
    uint8_t *data;                            /**< Frame data */
    frame_info_t info;
} frame_t;

esp_err_t frame_allocate(int nb_of_fb, size_t fb_size);
// 仅在消费者任务已停止且 USB 未运行时释放。
void frame_free_all(void);
void frame_discard_filled(void);
uint32_t frame_take_dropped_count(void);

void frame_reset(frame_t *frame);

esp_err_t frame_return_empty(frame_t *frame);

esp_err_t frame_send_filled(frame_t *frame);

esp_err_t frame_add_data(frame_t *frame, const uint8_t *data, size_t data_len);

frame_t *frame_get_empty(void);

frame_t *frame_get_filled(void);

/** 阻塞等待已接收帧，若队列中积压多帧则丢弃旧帧只返回最新一帧。 */
frame_t *frame_get_filled_latest(void);

#ifdef __cplusplus
}
#endif
