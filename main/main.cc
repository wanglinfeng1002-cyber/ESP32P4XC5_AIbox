// -*- coding: utf-8 -*-
#include <esp_log.h>
#include <esp_err.h>
#include <esp_system.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <driver/gpio.h>
#include <esp_event.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "application.h"

#define TAG "main"

static const char* ResetReasonName(esp_reset_reason_t reason)
{
    switch (reason) {
        case ESP_RST_POWERON:   return "上电复位(POWERON)";
        case ESP_RST_EXT:       return "外部引脚复位(EXT)";
        case ESP_RST_SW:        return "软件复位(SW)";
        case ESP_RST_PANIC:     return "异常崩溃(PANIC)";
        case ESP_RST_INT_WDT:   return "中断看门狗(INT_WDT)";
        case ESP_RST_TASK_WDT:  return "任务看门狗(TASK_WDT)";
        case ESP_RST_WDT:       return "其他看门狗(WDT)";
        case ESP_RST_DEEPSLEEP: return "深睡唤醒(DEEPSLEEP)";
        case ESP_RST_BROWNOUT:  return "欠压复位(BROWNOUT)";
        case ESP_RST_SDIO:      return "SDIO复位(SDIO)";
        case ESP_RST_USB:       return "USB外设复位(USB)";
        case ESP_RST_JTAG:      return "JTAG复位(JTAG)";
        case ESP_RST_EFUSE:     return "eFuse错误(EFUSE)";
        case ESP_RST_PWR_GLITCH:return "电源毛刺(PWR_GLITCH)";
        case ESP_RST_CPU_LOCKUP:return "CPU锁死(CPU_LOCKUP)";
        default:                return "未知(UNKNOWN)";
    }
}

extern "C" void app_main(void)
{
    const esp_reset_reason_t reset_reason = esp_reset_reason();
    ESP_LOGW(TAG, "📌 系统启动，上次复位原因：%s (%d)", ResetReasonName(reset_reason), static_cast<int>(reset_reason));

    // Initialize NVS flash for WiFi configuration
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Erasing NVS flash to fix corruption");
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // Initialize and run the application
    auto& app = Application::GetInstance();
    app.Initialize();
    app.Run();  // This function runs the main event loop and never returns
}
