/*
 * SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * 由 usb_extend_screen 示例 app_usb.c 裁剪：仅初始化 Vendor 接口。
 */

#include <stdint.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_private/usb_phy.h"
#include "usb_descriptors.h"
#include "device/usbd.h"
#include "app_usb.h"

static const char *TAG = "usb_screen_usb";
static usb_phy_handle_t s_phy_hdl;

static esp_err_t usb_phy_init(void)
{
    if (s_phy_hdl) {
        return ESP_OK;
    }

    usb_phy_config_t phy_conf = {
        .controller = USB_PHY_CTRL_OTG,
        .otg_mode = USB_OTG_MODE_DEVICE,
        .otg_speed = USB_PHY_SPEED_UNDEFINED,
    };

#if CONFIG_TINYUSB_RHPORT_HS
    phy_conf.target = USB_PHY_TARGET_UTMI;
    phy_conf.otg_speed = USB_PHY_SPEED_HIGH;
#else
    phy_conf.target = USB_PHY_TARGET_INT;
    phy_conf.otg_speed = USB_PHY_SPEED_FULL;
#endif

    ESP_RETURN_ON_ERROR(usb_new_phy(&phy_conf, &s_phy_hdl), TAG, "USB PHY init failed");
    return ESP_OK;
}

static void tusb_device_task(void *arg)
{
    (void)arg;
    while (1) {
        tud_task();
    }
}

esp_err_t app_usb_init(void)
{
    esp_err_t ret = ESP_OK;

    ESP_RETURN_ON_ERROR(usb_phy_init(), TAG, "USB PHY init failed");
    bool usb_init = tusb_init();
    if (!usb_init) {
        ESP_LOGE(TAG, "USB Device Stack Init Fail");
        return ESP_FAIL;
    }

    ret = app_vendor_init();
    ESP_RETURN_ON_FALSE(ret == ESP_OK, ESP_FAIL, TAG, "app_vendor_init failed");

    xTaskCreate(tusb_device_task, "tusb_device_task", 4096, NULL, CONFIG_USB_TASK_PRIORITY, NULL);
    return ret;
}

/************************** TinyUSB callbacks **************************/
void tud_mount_cb(void)
{
    ESP_LOGI(TAG, "USB Mount");
}

void tud_umount_cb(void)
{
    ESP_LOGI(TAG, "USB Un-Mount");
}

void tud_suspend_cb(bool remote_wakeup_en)
{
    (void) remote_wakeup_en;
    ESP_LOGI(TAG, "USB Suspend");
}

void tud_resume_cb(void)
{
    ESP_LOGI(TAG, "USB Resume");
}
