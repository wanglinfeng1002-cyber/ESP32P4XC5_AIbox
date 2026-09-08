// -*- coding: utf-8 -*-
#include "ai_chat_autotest.h"

#include "ai_chat_page.h"
#include "app_task_manager.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

#ifndef AI_CHAT_AUTOTEST_ON_BOOT
#define AI_CHAT_AUTOTEST_ON_BOOT 0
#endif

static const char *TAG = "ai_chat_test";

#if AI_CHAT_AUTOTEST_ON_BOOT
static void log_internal_heap(const char *stage) {
  ESP_LOGI(TAG, "📊 %s 内部RAM 可用=%u 最大连续=%u", stage,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL |
                                             MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL |
                                                      MALLOC_CAP_8BIT));
}

static void switch_page_and_wait(app_page_t page, const char *name,
                                 uint32_t wait_ms) {
  ESP_LOGI(TAG, "🧪 模拟触摸切页 -> %s", name);
  app_task_manager_request_switch(page);
  vTaskDelay(pdMS_TO_TICKS(wait_ms));
  log_internal_heap(name);
}

static void autotest_task(void *arg) {
  (void)arg;

  ESP_LOGI(TAG, "🧪 页面运行时触摸闭环自测任务启动");
  vTaskDelay(pdMS_TO_TICKS(10000));
  log_internal_heap("自测开始");

  // 🧪 逐页模拟触摸导航，覆盖主页入口能到达的主要页面
  switch_page_and_wait(APP_PAGE_PROVISION, "provision", 4500);
  switch_page_and_wait(APP_PAGE_HOME, "home_after_provision", 2500);
  switch_page_and_wait(APP_PAGE_FLIP_CLOCK, "flip_clock", 4500);
  switch_page_and_wait(APP_PAGE_HOME, "home_after_flip_clock", 2500);
  switch_page_and_wait(APP_PAGE_STOCK, "stock", 6000);
  switch_page_and_wait(APP_PAGE_HOME, "home_after_stock", 2500);
  switch_page_and_wait(APP_PAGE_GAME, "game", 6000);
  switch_page_and_wait(APP_PAGE_HOME, "home_after_game", 2500);
  switch_page_and_wait(APP_PAGE_AUDIO_SPECTRUM, "audio_spectrum", 9000);
  switch_page_and_wait(APP_PAGE_HOME, "home_after_spectrum", 2500);
  switch_page_and_wait(APP_PAGE_SECONDARY_DISPLAY, "secondary_display", 6000);
  switch_page_and_wait(APP_PAGE_HOME, "home_after_secondary", 2500);
  switch_page_and_wait(APP_PAGE_AI_CHAT, "ai_chat", 12000);

  log_internal_heap("模拟按下前");
  ai_chat_page_test_press();
  vTaskDelay(pdMS_TO_TICKS(3500));

  ai_chat_page_test_release();
  vTaskDelay(pdMS_TO_TICKS(3500));

  switch_page_and_wait(APP_PAGE_HOME, "home_after_ai_chat", 4000);

  ESP_LOGI(TAG, "✅ 页面运行时触摸闭环自测完成");
  vTaskDeleteWithCaps(NULL);
}
#endif

void ai_chat_autotest_start_once(void) {
#if AI_CHAT_AUTOTEST_ON_BOOT
  BaseType_t ok =
      xTaskCreateWithCaps(autotest_task, "ai_chat_test", 4096, NULL, 3, NULL,
                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (ok != pdPASS) {
    ESP_LOGE(TAG, "❌ 页面运行时触摸闭环自测任务创建失败");
  }
#else
  ESP_LOGD(TAG, "🧪 页面运行时触摸闭环自测未启用");
#endif
}
