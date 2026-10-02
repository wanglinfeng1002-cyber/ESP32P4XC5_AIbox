/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * USB 副屏入口：串起显示层(JPEG 解码 + 面板)与 USB 设备层(Vendor Bulk)。
 */

#include "usb_screen.h"
#include "app_lcd.h"
#include "app_usb.h"
#if CFG_TUD_HID
#include "app_touch.h"
#endif
#if CFG_TUD_MSC
#include "app_assets.h"
#endif
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "usb_screen";

esp_err_t usb_screen_start(esp_lcd_panel_handle_t panel,
                           i2c_master_bus_handle_t i2c_bus)
{
    ESP_RETURN_ON_FALSE(panel != NULL, ESP_ERR_INVALID_ARG, TAG, "panel 为空");

    // 先准备显示层：vendor 接收任务收到帧后要用到 JPEG 解码器和 framebuffer。
    ESP_RETURN_ON_ERROR(app_lcd_init(panel), TAG, "显示层初始化失败");
#if CFG_TUD_MSC
    // 枚举前挂好 U 盘分区；失败不致命，MSC 会向 PC 报无介质。
    esp_err_t assets_ret = app_assets_init();
    if (assets_ret != ESP_OK) {
        ESP_LOGW(TAG, "assets 分区挂载失败：原因=%s，U 盘功能不可用",
                 esp_err_to_name(assets_ret));
    }
#endif
    esp_err_t usb_ret = app_usb_init();
    if (usb_ret != ESP_OK) {
        app_lcd_deinit();
        ESP_LOGE(TAG, "USB 设备初始化失败：原因=%s", esp_err_to_name(usb_ret));
        return usb_ret;
    }
#if CFG_TUD_HID
    if (i2c_bus != NULL) {
        // 触摸失败不致命：屏幕仍可作纯显示扩展屏使用。
        esp_err_t touch_ret = app_touch_init(i2c_bus);
        if (touch_ret != ESP_OK) {
            ESP_LOGW(TAG, "触摸初始化失败：原因=%s，仅显示模式继续",
                     esp_err_to_name(touch_ret));
        }
    }
#else
    (void)i2c_bus;
#endif

    ESP_LOGI(TAG, "USB 副屏已启动，等待 PC 端 IDD 驱动连接（VID=0x%04X PID=0x%04X）",
             CONFIG_TUSB_VID, CONFIG_TUSB_PID);
    return ESP_OK;
}
