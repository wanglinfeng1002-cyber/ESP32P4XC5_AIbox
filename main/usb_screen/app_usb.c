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
static TaskHandle_t s_usb_task;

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

    ESP_RETURN_ON_ERROR(usb_new_phy(&phy_conf, &s_phy_hdl), TAG, "USB PHY 初始化失败");
    return ESP_OK;
}

static void tusb_device_task(void *arg)
{
    (void)arg;
    while (1) {
        tud_task_ext(5, false);
        app_vendor_poll();
#if CFG_TUD_HID
        app_hid_poll();
#endif
    }
}

esp_err_t app_usb_init(void)
{
    esp_err_t ret = ESP_OK;
    ESP_RETURN_ON_FALSE(s_usb_task == NULL, ESP_ERR_INVALID_STATE, TAG, "USB 已初始化");
    ESP_RETURN_ON_FALSE(CONFIG_TUSB_VID != 0x303A || CONFIG_TUSB_PID != 0x2987,
                        ESP_ERR_INVALID_ARG, TAG, "MSC 复合设备不能使用 PID 0x2987，请配置为 0x2986");
    ESP_RETURN_ON_ERROR(app_vendor_init(), TAG, "USB 帧池初始化失败");
#if CFG_TUD_HID
    ESP_GOTO_ON_ERROR(app_hid_init(), fail, TAG, "HID 初始化失败");
#endif

    ESP_GOTO_ON_ERROR(usb_phy_init(), fail, TAG, "USB PHY 初始化失败");
    bool usb_init = tusb_init();
    if (!usb_init) {
        ESP_LOGE(TAG, "USB 设备栈初始化失败");
        ret = ESP_FAIL;
        goto fail;
    }

    if (xTaskCreate(tusb_device_task, "tusb_device_task", 4096, NULL,
                    CONFIG_USB_TASK_PRIORITY, &s_usb_task) != pdPASS) {
        tud_deinit(CONFIG_USB_HS ? 1 : 0);
        ret = ESP_ERR_NO_MEM;
        goto fail;
    }
    return ret;
fail:
    if (s_phy_hdl) usb_del_phy(s_phy_hdl);
    s_phy_hdl = NULL;
#if CFG_TUD_HID
    app_hid_deinit();
#endif
    app_vendor_deinit();
    return ret;
}

/************************** TinyUSB 回调 **************************/
void tud_mount_cb(void)
{
    app_vendor_reset();
#if CFG_TUD_HID
    app_hid_reset();
#endif
    ESP_LOGI(TAG, "USB 设备已挂载");
}

void tud_umount_cb(void)
{
    app_vendor_reset();
#if CFG_TUD_HID
    app_hid_reset();
#endif
    ESP_LOGI(TAG, "USB 设备已卸载");
}

void tud_suspend_cb(bool remote_wakeup_en)
{
    (void) remote_wakeup_en;
    app_vendor_reset();
#if CFG_TUD_HID
    app_hid_reset();
#endif
    ESP_LOGI(TAG, "USB 设备已挂起");
}

void tud_resume_cb(void)
{
    app_vendor_reset();
    ESP_LOGI(TAG, "USB 设备已恢复");
}
