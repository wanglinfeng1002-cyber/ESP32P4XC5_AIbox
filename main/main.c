// -*- coding: utf-8 -*-
/**
 * @file main.c
 * @brief ESP32-P4 6.2 寸桌搭应用入口
 *
 * 从范例工程 esp32p4_6.2in_axs15260d 移植。屏幕上电、LVGL 接入和触摸挂载
 * 走本工程原有的面板描述表（改屏见 lcd_panel_select.h），板级封装在
 * main/app/board_display.c。
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "app_assets.h"
#include "app_init.h"
#include "app_page_runtime.h"
#include "app_ui.h"
#include "app_ui_events.h"
#include "board_display.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

static const char *TAG = "main";

void app_main(void) {
  ESP_LOGI(TAG, "🚀 ESP32-P4 6.2 寸桌搭启动");
  ESP_LOGI(TAG, "📋 设备固定横屏显示");

  ESP_ERROR_CHECK(app_nvs_init());

  // 📡 Wi-Fi 走 C5（ESP-Hosted SDIO）。必须在建 UI 之前就绪：配网页初始化时
  //    会直接调用 wifi_scanner_init()。没有 C5 时只是没网，不阻塞界面。
  if (app_hosted_wifi_init() != ESP_OK) {
    ESP_LOGW(TAG, "⚠️ ESP-Hosted 未就绪，本次启动无 Wi-Fi 功能");
  }

  ESP_ERROR_CHECK(board_display_init());

  ESP_LOGI(TAG, "🎨 启动应用主界面...");
  bool ui_ready = false;
  if (app_page_runtime_lvgl_lock(1000)) {
    esp_err_t asset_err = app_assets_init();
    if (asset_err != ESP_OK) {
      ESP_LOGE(TAG, "❌ 应用静态素材初始化失败: %s，请检查 C 数组素材是否完整",
               esp_err_to_name(asset_err));
    } else {
      app_assets_warmup_game_fonts();
      app_ui_init();
      app_ui_events_init();
      lv_refr_now(board_display_get_lvgl_display());
      ui_ready = true;
    }
    app_page_runtime_lvgl_unlock();
  }

  if (ui_ready) {
    vTaskDelay(pdMS_TO_TICKS(50));
    board_display_backlight_set(100);
  } else {
    ESP_LOGW(TAG, "⚠️ UI 未就绪，保持背光关闭以避免白屏");
  }

  ESP_LOGI(TAG, "✅ 启动完成");
  while (1) {
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}
