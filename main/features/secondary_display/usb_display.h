/**
 * @file usb_display.h
 * @brief USB 副屏 JPEG 帧显示接口
 */

#ifndef USB_DISPLAY_H
#define USB_DISPLAY_H

#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define USB_DISPLAY_LOGICAL_W CONFIG_USB_EXTEND_SCREEN_HEIGHT
#define USB_DISPLAY_LOGICAL_H CONFIG_USB_EXTEND_SCREEN_WIDTH
#define USB_DISPLAY_PHYSICAL_W 452
#define USB_DISPLAY_PHYSICAL_H 1280
#define USB_DISPLAY_BPP 16

typedef enum {
    USB_DISPLAY_FRAME_RGB565 = 0,
    USB_DISPLAY_FRAME_RGB888 = 1,
    USB_DISPLAY_FRAME_YUV420 = 2,
    USB_DISPLAY_FRAME_JPG = 3,
} usb_display_frame_type_t;

esp_err_t usb_display_init(void);
esp_err_t usb_display_attach(lv_obj_t *parent);
void usb_display_detach(void);
void usb_display_set_back_cb(void (*cb)(void *user_ctx), void *user_ctx);
void usb_display_show_status(const char *text);
void usb_display_draw_frame(uint8_t type, uint8_t *buf, uint32_t len,
                            uint16_t width, uint16_t height);

#ifdef __cplusplus
}
#endif

#endif // USB_DISPLAY_H
