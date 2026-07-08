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
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "usb_screen";

esp_err_t usb_screen_start(esp_lcd_panel_handle_t panel)
{
    ESP_RETURN_ON_FALSE(panel != NULL, ESP_ERR_INVALID_ARG, TAG, "panel 为空");

    // 先准备显示层：vendor 接收任务收到帧后要用到 JPEG 解码器和 framebuffer。
    ESP_RETURN_ON_ERROR(app_lcd_init(panel), TAG, "显示层初始化失败");
    ESP_RETURN_ON_ERROR(app_usb_init(), TAG, "USB 设备初始化失败");

    ESP_LOGI(TAG, "USB 副屏已启动，等待 PC 端 IDD 驱动连接（VID=0x%04X PID=0x%04X）",
             CONFIG_TUSB_VID, CONFIG_TUSB_PID);
    return ESP_OK;
}
