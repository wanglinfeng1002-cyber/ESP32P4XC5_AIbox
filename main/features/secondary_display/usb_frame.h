/**
 * @file usb_frame.h
 * @brief USB 副屏帧队列
 */

#ifndef USB_FRAME_H
#define USB_FRAME_H

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t type;
    uint16_t width;
    uint16_t height;
    uint32_t received;
    uint32_t total;
} frame_info_t;

typedef struct {
    size_t data_buffer_len;
    size_t data_len;
    uint8_t *data;
    frame_info_t info;
} frame_t;

esp_err_t frame_allocate(int nb_of_fb, size_t fb_size);
void frame_reset(frame_t *frame);
esp_err_t frame_return_empty(frame_t *frame);
esp_err_t frame_send_filled(frame_t *frame);
esp_err_t frame_add_data(frame_t *frame, const uint8_t *data, size_t data_len);
frame_t *frame_get_empty(void);
frame_t *frame_get_filled(void);
frame_t *frame_get_latest_filled(void);
frame_t *frame_get_latest_filled_timeout(uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif // USB_FRAME_H
