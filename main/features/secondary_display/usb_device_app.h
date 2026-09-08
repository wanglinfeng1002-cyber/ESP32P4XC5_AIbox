/**
 * @file usb_device_app.h
 * @brief TinyUSB 副屏设备栈
 */

#ifndef USB_DEVICE_APP_H
#define USB_DEVICE_APP_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t usb_device_app_init(void);
esp_err_t usb_vendor_app_init(void);
void usb_device_app_stop_page(void);

#ifdef __cplusplus
}
#endif

#endif // USB_DEVICE_APP_H
