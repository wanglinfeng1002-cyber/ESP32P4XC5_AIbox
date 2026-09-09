// -*- coding: utf-8 -*-
// 🧩 极简运行时实现，设计说明见 app_page_runtime.h。

#include "app_page_runtime.h"

#include "esp_log.h"
#include "esp_lvgl_port.h"

static const char *TAG = "runtime";

void app_page_runtime_init(void) { ESP_LOGI(TAG, "🧩 运行时已就绪（单屏模式）"); }

bool app_page_runtime_lvgl_lock(uint32_t timeout_ms) {
  // ⚠️ esp_lvgl_port 把 0 当成“无限等待”。这里把 0 明确解释为“快速尝试”，
  //    避免调用方误以为拿不到锁会立即返回却实际上永久阻塞。
  return lvgl_port_lock(timeout_ms == 0 ? 1 : timeout_ms);
}

void app_page_runtime_lvgl_unlock(void) { lvgl_port_unlock(); }

esp_err_t app_page_runtime_lvgl_async_call(lv_async_cb_t cb, void *user_ctx) {
  if (!cb) {
    return ESP_ERR_INVALID_ARG;
  }
  if (!app_page_runtime_lvgl_lock(100)) {
    return ESP_ERR_TIMEOUT;
  }
  const lv_result_t res = lv_async_call(cb, user_ctx);
  app_page_runtime_lvgl_unlock();
  return res == LV_RESULT_OK ? ESP_OK : ESP_FAIL;
}

lv_timer_t *app_page_runtime_timer_create(app_page_t page, lv_timer_cb_t cb,
                                          uint32_t period_ms, void *user_ctx) {
  (void)page;
  if (!cb) {
    return NULL;
  }
  return lv_timer_create(cb, period_ms, user_ctx);
}

void app_page_runtime_timer_delete(lv_timer_t **timer) {
  if (timer && *timer) {
    lv_timer_delete(*timer);
    *timer = NULL;
  }
}

// ── 以下为兼容空实现：单屏应用里任务与应用同生命周期，无需按页登记回收 ──
esp_err_t app_page_runtime_track_task(app_page_t page, const char *name,
                                      TaskHandle_t handle) {
  (void)page;
  (void)name;
  (void)handle;
  return ESP_OK;
}

void app_page_runtime_untrack_task(TaskHandle_t handle) { (void)handle; }

void app_page_runtime_untrack_current_task(void) {}
