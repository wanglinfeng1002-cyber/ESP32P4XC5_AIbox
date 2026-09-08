// -*- coding: utf-8 -*-
#include "app_task_manager.h"

#include <stdbool.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "app_page_catalog.h"
#include "app_page_runtime.h"
#include "board_display.h"
static const char *TAG = "task_mgr";

static app_page_ops_t s_page_ops[APP_PAGE_MAX];
static app_page_t s_current_page = APP_PAGE_HOME;
static app_page_t s_pending_page = APP_PAGE_HOME;
static app_page_t s_switch_old_page = APP_PAGE_HOME;
static int64_t s_switch_start_us = 0;
static bool s_initialized = false;
static bool s_switch_pending = false;
static bool s_switch_active = false;
// 🔒 守护 s_switch_pending / s_switch_active / s_pending_page 这些跨任务读写的状态机字段。
// 写入只发生在 request_switch（任意任务）和异步回调（LVGL 任务），但合并/丢失请求的窗口
// 全部依赖原子地"检查 + 设置"，所以这里用纯软件 spinlock 保护。
static portMUX_TYPE s_switch_mux = portMUX_INITIALIZER_UNLOCKED;

/* 🧹 异步切页运行在 LVGL 任务中，等待过长会卡 UI；给后台页一个短暂退出窗口即可消掉常见的尾任务竞态 */
#define APP_TASK_MANAGER_ASYNC_EXIT_WAIT_MS 300

const char *app_task_manager_page_name(app_page_t page) {
  return app_page_catalog_name(page);
}

void app_task_manager_init(void) {
  // 🔒 用临界区保护"检查 + 初始化"，避免多个任务并发调用时重复 memset / 重复 enter
  static portMUX_TYPE init_mux = portMUX_INITIALIZER_UNLOCKED;
  taskENTER_CRITICAL(&init_mux);
  if (s_initialized) {
    taskEXIT_CRITICAL(&init_mux);
    return;
  }
  memset(s_page_ops, 0, sizeof(s_page_ops));
  s_current_page = APP_PAGE_HOME;
  s_initialized = true;
  taskEXIT_CRITICAL(&init_mux);

  // 这些调用涉及 mutex/log/LVGL 性能埋点，必须在临界区外完成
  app_page_runtime_init();
  board_display_perf_set_page(app_task_manager_page_name(APP_PAGE_HOME));
  app_page_runtime_page_enter(APP_PAGE_HOME);
  ESP_LOGI(TAG, "🔧 页面任务管理器初始化完成");
}

esp_err_t app_task_manager_register_page(app_page_t page,
                                         const app_page_ops_t *ops) {
  if (!s_initialized) {
    app_task_manager_init();
  }
  if (page < 0 || page >= APP_PAGE_MAX || !ops) {
    return ESP_ERR_INVALID_ARG;
  }
  s_page_ops[page] = *ops;
  ESP_LOGI(TAG, "🧩 注册页面: %s", app_task_manager_page_name(page));
  return ESP_OK;
}

esp_err_t app_task_manager_switch(app_page_t page) {
  if (!s_initialized) {
    app_task_manager_init();
  }
  if (page < 0 || page >= APP_PAGE_MAX) {
    return ESP_ERR_INVALID_ARG;
  }
  if (page == s_current_page) {
    ESP_LOGI(TAG, "✅ 页面已在前台: %s", app_task_manager_page_name(page));
    return ESP_OK;
  }

  app_page_t old_page = s_current_page;
  const app_page_ops_t *old_ops = &s_page_ops[old_page];
  const app_page_ops_t *new_ops = &s_page_ops[page];

  ESP_LOGI(TAG, "⛓️ 页面切换: %s -> %s",
           app_task_manager_page_name(old_page),
           app_task_manager_page_name(page));

  const int64_t start_us = esp_timer_get_time();
  app_page_runtime_page_request_stop(old_page);
  if (old_ops->exit) {
    const int64_t exit_start_us = esp_timer_get_time();
    old_ops->exit(old_ops->ctx);
    ESP_LOGI(TAG, "⏱️ 页面退出耗时: %s %lld ms",
             app_task_manager_page_name(old_page),
             (long long)((esp_timer_get_time() - exit_start_us) / 1000));
  }
  app_page_runtime_page_finish_exit(old_page, 2500);

  taskENTER_CRITICAL(&s_switch_mux);
  s_current_page = page;
  taskEXIT_CRITICAL(&s_switch_mux);
  board_display_perf_set_page(app_task_manager_page_name(page));
  app_page_runtime_page_enter(page);
  if (new_ops->enter) {
    const int64_t enter_start_us = esp_timer_get_time();
    new_ops->enter(new_ops->ctx);
    ESP_LOGI(TAG, "⏱️ 页面进入耗时: %s %lld ms",
             app_task_manager_page_name(page),
             (long long)((esp_timer_get_time() - enter_start_us) / 1000));
  }
  app_page_runtime_dump(page, "进入后");
  ESP_LOGI(TAG, "✅ 页面切换完成: %s -> %s, 总耗时 %lld ms",
           app_task_manager_page_name(old_page),
           app_task_manager_page_name(page),
           (long long)((esp_timer_get_time() - start_us) / 1000));
  return ESP_OK;
}

static void app_task_manager_switch_async_cb(void *user_data);

static void app_task_manager_finish_enter(app_page_t page) {
  const app_page_ops_t *new_ops = &s_page_ops[page];

  if (new_ops->enter) {
    const int64_t enter_start_us = esp_timer_get_time();
    new_ops->enter(new_ops->ctx);
    ESP_LOGI(TAG, "⏱️ 页面进入耗时: %s %lld ms",
             app_task_manager_page_name(page),
             (long long)((esp_timer_get_time() - enter_start_us) / 1000));
  }
  app_page_runtime_dump(page, "进入后");

  ESP_LOGI(TAG, "✅ 页面切换完成: %s -> %s, 总耗时 %lld ms",
           app_task_manager_page_name(s_switch_old_page),
           app_task_manager_page_name(page),
           (long long)((esp_timer_get_time() - s_switch_start_us) / 1000));

  // 🔒 进入后原子地把 active 置 0 + 检查 pending，避免与 request_switch 撕裂
  bool need_chain = false;
  taskENTER_CRITICAL(&s_switch_mux);
  s_switch_active = false;
  if (s_switch_pending) {
    need_chain = true;
  }
  taskEXIT_CRITICAL(&s_switch_mux);

  if (need_chain) {
    esp_err_t ret =
        app_page_runtime_lvgl_async_call(app_task_manager_switch_async_cb, NULL);
    if (ret != ESP_OK) {
      taskENTER_CRITICAL(&s_switch_mux);
      s_switch_pending = false;
      taskEXIT_CRITICAL(&s_switch_mux);
      ESP_LOGW(TAG, "⚠️ 连续页面切换投递失败: %s", esp_err_to_name(ret));
    }
  }
}

static void app_task_manager_switch_async_cb(void *user_data) {
  LV_UNUSED(user_data);

  // 🔒 把"有 pending + 不 active + 取出 pending_page"做成单一原子段
  app_page_t page;
  bool proceed = false;
  taskENTER_CRITICAL(&s_switch_mux);
  if (s_switch_pending && !s_switch_active) {
    page = s_pending_page;
    s_switch_pending = false;
    proceed = true;
  }
  taskEXIT_CRITICAL(&s_switch_mux);
  if (!proceed) {
    return;
  }

  if (page == s_current_page) {
    ESP_LOGI(TAG, "✅ 页面已在前台: %s", app_task_manager_page_name(page));
    return;
  }

  app_page_t old_page = s_current_page;
  const app_page_ops_t *old_ops = &s_page_ops[old_page];
  ESP_LOGI(TAG, "⛓️ 页面切换: %s -> %s",
           app_task_manager_page_name(old_page),
           app_task_manager_page_name(page));

  taskENTER_CRITICAL(&s_switch_mux);
  s_switch_active = true;
  taskEXIT_CRITICAL(&s_switch_mux);

  s_switch_old_page = old_page;
  s_switch_start_us = esp_timer_get_time();
  app_page_runtime_page_request_stop(old_page);
  if (old_ops->exit) {
    const int64_t exit_start_us = esp_timer_get_time();
    old_ops->exit(old_ops->ctx);
    ESP_LOGI(TAG, "⏱️ 页面退出耗时: %s %lld ms",
             app_task_manager_page_name(old_page),
             (long long)((esp_timer_get_time() - exit_start_us) / 1000));
  }
  app_page_runtime_page_finish_exit(old_page,
                                    APP_TASK_MANAGER_ASYNC_EXIT_WAIT_MS);

  // 🔒 写入 s_current_page 必须与 request_switch 的读临界区互斥，否则
  // request_switch 在跨核场景下可能读到旧值，把对新页的请求误判为"已在前台"
  taskENTER_CRITICAL(&s_switch_mux);
  s_current_page = page;
  taskEXIT_CRITICAL(&s_switch_mux);
  board_display_perf_set_page(app_task_manager_page_name(page));
  app_page_runtime_page_enter(page);
  app_task_manager_finish_enter(page);
}

esp_err_t app_task_manager_request_switch(app_page_t page) {
  if (!s_initialized) {
    app_task_manager_init();
  }
  if (page < 0 || page >= APP_PAGE_MAX) {
    return ESP_ERR_INVALID_ARG;
  }

  // 🔒 原子化更新 pending 状态，决定是否需要投递异步回调
  bool need_post = false;
  bool already_front = false;
  bool merged = false;
  app_page_t prev_pending = APP_PAGE_HOME;

  taskENTER_CRITICAL(&s_switch_mux);
  if (page == s_current_page && !s_switch_pending && !s_switch_active) {
    already_front = true;
  } else if (s_switch_pending || s_switch_active) {
    prev_pending = s_pending_page;
    s_pending_page = page;
    s_switch_pending = true;
    merged = true;
  } else {
    s_pending_page = page;
    s_switch_pending = true;
    need_post = true;
  }
  taskEXIT_CRITICAL(&s_switch_mux);

  if (already_front) {
    ESP_LOGI(TAG, "✅ 页面已在前台: %s", app_task_manager_page_name(page));
    return ESP_OK;
  }
  if (merged) {
    ESP_LOGW(TAG, "⏳ 页面切换请求合并: %s -> %s",
             app_task_manager_page_name(prev_pending),
             app_task_manager_page_name(page));
    return ESP_OK;
  }

  esp_err_t ret =
      app_page_runtime_lvgl_async_call(app_task_manager_switch_async_cb, NULL);
  if (ret != ESP_OK) {
    taskENTER_CRITICAL(&s_switch_mux);
    s_switch_pending = false;
    taskEXIT_CRITICAL(&s_switch_mux);
    ESP_LOGW(TAG, "⚠️ 页面切换投递失败: %s", esp_err_to_name(ret));
    return ret;
  }
  (void)need_post;
  return ESP_OK;
}

app_page_t app_task_manager_current_page(void) {
  return s_current_page;
}
