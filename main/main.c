// -*- coding: utf-8 -*-
/**
 * @file main.c
 * @brief ESP32-P4 6.2 寸小智入口
 *
 * 形态对齐杰理 AC7923AF_XiaoZhi_AXS15260D_6_2in（同一块 AXS15260D 1280x452 屏）：
 * 一块常驻主屏（状态栏 + 表情 + 聊天气泡）+ 待机翻页时钟层。
 *
 * 屏幕上电、LVGL 接入和触摸挂载走本工程原有的面板描述表（改屏见
 * lcd_panel_select.h），板级封装在 main/app/board_display.c。
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "app_assets.h"
#include "app_init.h"
#include "app_page_runtime.h"
#include "board_display.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "xz_shell.h"

static const char *TAG = "main";

void app_main(void) {
  ESP_LOGI(TAG, "🚀 ESP32-P4 6.2 寸小智启动");

  ESP_ERROR_CHECK(app_nvs_init());

  // 📡 Wi-Fi 走 C5（ESP-Hosted SDIO）。没有 C5 时只是没网，不阻塞界面。
  if (app_hosted_wifi_init() != ESP_OK) {
    ESP_LOGW(TAG, "⚠️ ESP-Hosted 未就绪，本次启动无 Wi-Fi 功能");
  }

  ESP_ERROR_CHECK(board_display_init());
  app_page_runtime_init();

  ESP_LOGI(TAG, "🎨 构建主屏...");
  bool ui_ready = false;
  if (app_page_runtime_lvgl_lock(1000)) {
    esp_err_t err = app_assets_init();
    if (err != ESP_OK) {
      ESP_LOGE(TAG, "❌ 素材初始化失败: %s", esp_err_to_name(err));
    } else if (xz_shell_create() == ESP_OK) {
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
