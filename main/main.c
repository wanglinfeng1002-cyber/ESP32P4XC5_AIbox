// -*- coding: utf-8 -*-
/**
 * @file main.c
 * @brief ESP32-P4 6.2 寸小智入口
 *
 * 形态对齐杰理 AC7923AF_XiaoZhi_AXS15260D_6_2in（同一块 AXS15260D 1280x452 屏）：
 * 一块常驻主屏（状态栏 + 表情 + 聊天气泡）+ 待机翻页时钟层，开机即为待机态。
 *
 * 唤醒有两条路，都由这里接线：
 *   1. 语音「你好小智」—— 小智组件内部自己武装 esp-sr 唤醒词（MQTT 连上后、
 *      每次回答结束后都会重新开启），不需要外部触发；
 *   2. 触摸 —— 点屏任意处退出待机并开始聆听。
 *
 * ⚠️ 小智必须等联网成功后再启动：它一上来就要 POST 小智 OTA 接口，网络没起来时
 *    会命中 lwIP 的 `tcpip_send_msg_wait_sem ... (Invalid mbox)` 断言直接复位，
 *    表现为开机反复重启。所以这里挂 wifi_scanner 的 CONNECTED 事件再拉起。
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include "app_assets.h"
#include "app_init.h"
#include "app_page_runtime.h"
#include "board_display.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "wifi_config_store.h"
#include "wifi_scanner.h"
#include "xiaozhi_chat_component.h"
#include "xz_shell.h"

static const char *TAG = "main";

// 小智组件的状态文本是中文短句，这里按关键词映射到外壳的四态
static xz_shell_state_t map_status(const char *text) {
  if (!text) {
    return XZ_SHELL_IDLE;
  }
  if (strstr(text, "聆听") || strstr(text, "说话")) {
    return XZ_SHELL_LISTENING;
  }
  if (strstr(text, "回答") && !strstr(text, "回答结束")) {
    return XZ_SHELL_SPEAKING;
  }
  if (strstr(text, "连接") || strstr(text, "准备") || strstr(text, "启动")) {
    return XZ_SHELL_CONNECTING;
  }
  return XZ_SHELL_IDLE;
}

// ⚠️ 回调来自小智自己的任务，碰 LVGL 前必须先拿锁
static void on_status(const char *text, void *user_ctx) {
  (void)user_ctx;
  ESP_LOGI(TAG, "🔔 小智状态: %s", text ? text : "(null)");
  if (app_page_runtime_lvgl_lock(200)) {
    xz_shell_set_state(map_status(text));
    app_page_runtime_lvgl_unlock();
  }
}

static void on_message(const char *role, const char *text, void *user_ctx) {
  (void)user_ctx;
  if (!text || !*text) {
    return;
  }
  const bool from_user = role && strcmp(role, "user") == 0;
  if (app_page_runtime_lvgl_lock(200)) {
    xz_shell_add_message(from_user, text);
    app_page_runtime_lvgl_unlock();
  }
}

static void on_chat_exit(void *user_ctx) {
  (void)user_ctx;
  ESP_LOGW(TAG, "⚠️ 小智组件已退出");
  if (app_page_runtime_lvgl_lock(200)) {
    xz_shell_set_state(XZ_SHELL_IDLE);
    app_page_runtime_lvgl_unlock();
  }
}

// 触摸唤醒：从 LVGL 事件回调进来，已经持有 LVGL 锁，这里只发起聆听
static void on_touch_wake(void) {
  if (!xiaozhi_chat_component_is_running()) {
    ESP_LOGW(TAG, "⚠️ 小智未运行，触摸唤醒忽略");
    return;
  }
  const esp_err_t ret = xiaozhi_chat_component_start_auto_listening();
  if (ret != ESP_OK) {
    ESP_LOGW(TAG, "⚠️ 触摸唤醒失败: %s", esp_err_to_name(ret));
  } else {
    ESP_LOGI(TAG, "🎤 触摸唤醒，开始聆听");
  }
}

// 💡 联网成功后才启动小智，避免网络未就绪时 OTA 请求打爆 lwIP
static void start_xiaozhi_once(void) {
  static bool started = false;
  if (started || xiaozhi_chat_component_is_running()) {
    return;
  }
  const xiaozhi_chat_component_config_t chat_cfg = {
      .status_cb = on_status,
      .message_cb = on_message,
      .exit_cb = on_chat_exit,
      .user_ctx = NULL,
  };
  const esp_err_t ret = xiaozhi_chat_component_start(&chat_cfg);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "❌ 小智组件启动失败: %s", esp_err_to_name(ret));
    return;
  }
  started = true;
  ESP_LOGI(TAG, "💡 已联网，小智组件启动（语音唤醒随 MQTT 连上后自动武装）");
}

static void on_wifi_event(wifi_scanner_event_t evt, const void *data,
                          void *user_ctx) {
  (void)user_ctx;
  switch (evt) {
    case WIFI_SCANNER_EVT_CONNECTED:
      ESP_LOGI(TAG, "📶 Wi-Fi 已连接: %s", data ? (const char *)data : "?");
      start_xiaozhi_once();
      break;
    case WIFI_SCANNER_EVT_CONNECT_FAILED:
      ESP_LOGW(TAG, "⚠️ Wi-Fi 连接失败");
      break;
    case WIFI_SCANNER_EVT_DISCONNECTED:
      ESP_LOGW(TAG, "⚠️ Wi-Fi 已断开");
      break;
    default:
      break;
  }
}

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
      xz_shell_set_wake_cb(on_touch_wake);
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

  // 📶 联网：有保存的配网信息就自动连，连上后回调里再拉起小智
  if (wifi_scanner_init(on_wifi_event, NULL) == ESP_OK) {
    wifi_config_store_t saved;
    if (wifi_config_store_load(&saved) == ESP_OK && saved.ssid[0]) {
      ESP_LOGI(TAG, "📶 使用已保存的配网信息连接: %s", saved.ssid);
      wifi_scanner_connect(saved.ssid, saved.password);
    } else {
      ESP_LOGW(TAG, "⚠️ NVS 无配网信息，暂不联网（配网 UI 待重做，见 README）");
    }
  } else {
    ESP_LOGE(TAG, "❌ wifi_scanner 初始化失败");
  }

  ESP_LOGI(TAG, "✅ 启动完成");
  while (1) {
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}
