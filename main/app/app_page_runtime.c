// -*- coding: utf-8 -*-
#include "app_page_runtime.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "freertos/semphr.h"

static const char *TAG = "page_runtime";

#define APP_PAGE_RUNTIME_MAX_TASKS 24
#define APP_PAGE_RUNTIME_MAX_TIMERS 32

typedef struct {
  bool stop_requested;
  uint32_t enter_count;
} app_page_runtime_state_t;

struct app_page_task_context {
  app_page_t page;
  const char *name;
  app_page_runtime_task_fn_t task_fn;
  void *user_ctx;
  TaskHandle_t handle;
  bool stop_requested;
  int64_t start_us;
};

typedef struct {
  bool used;
  bool wrapped;
  app_page_t page;
  TaskHandle_t handle;
  app_page_task_context_t *ctx;
  char name[24];
} app_page_task_slot_t;

typedef struct {
  bool used;
  app_page_t page;
  lv_timer_t *timer;
} app_page_timer_slot_t;

static app_page_runtime_state_t s_page_states[APP_PAGE_MAX];
static app_page_task_slot_t s_tasks[APP_PAGE_RUNTIME_MAX_TASKS];
static app_page_timer_slot_t s_timers[APP_PAGE_RUNTIME_MAX_TIMERS];
static SemaphoreHandle_t s_lock;
static bool s_initialized;

static void runtime_lock(void) {
  if (s_lock) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
  }
}

static void runtime_unlock(void) {
  if (s_lock) {
    xSemaphoreGive(s_lock);
  }
}

static bool valid_page(app_page_t page) {
  return page >= 0 && page < APP_PAGE_MAX;
}

static const char *reset_reason_name(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON:
      return "上电复位";
    case ESP_RST_EXT:
      return "外部复位";
    case ESP_RST_SW:
      return "软件复位";
    case ESP_RST_PANIC:
      return "异常复位";
    case ESP_RST_INT_WDT:
      return "中断看门狗";
    case ESP_RST_TASK_WDT:
      return "任务看门狗";
    case ESP_RST_WDT:
      return "其它看门狗";
    case ESP_RST_DEEPSLEEP:
      return "深睡眠唤醒";
    case ESP_RST_BROWNOUT:
      return "掉电复位";
    case ESP_RST_SDIO:
      return "SDIO复位";
    default:
      return "未知复位";
  }
}

void app_page_runtime_init(void) {
  // 🔒 用临界区保护"创建 mutex + 发布 s_initialized"这一对动作。
  // 否则两个任务并发首次调用会重复创建 mutex（前一个泄漏），
  // 或某任务在 s_initialized 已置位但 s_lock 还未发布的窗口内
  // 走到 runtime_lock() 看到 NULL 而以无锁状态运行。
  static portMUX_TYPE init_mux = portMUX_INITIALIZER_UNLOCKED;
  taskENTER_CRITICAL(&init_mux);
  if (s_initialized) {
    taskEXIT_CRITICAL(&init_mux);
    return;
  }
  bool need_create = (s_lock == NULL);
  taskEXIT_CRITICAL(&init_mux);

  SemaphoreHandle_t new_lock = need_create ? xSemaphoreCreateMutex() : NULL;

  taskENTER_CRITICAL(&init_mux);
  if (s_initialized) {
    // 期间其它任务已完成初始化，回收本次创建的多余 mutex
    taskEXIT_CRITICAL(&init_mux);
    if (new_lock) {
      vSemaphoreDelete(new_lock);
    }
    return;
  }
  if (need_create && new_lock) {
    s_lock = new_lock;
  }
  memset(s_page_states, 0, sizeof(s_page_states));
  memset(s_tasks, 0, sizeof(s_tasks));
  memset(s_timers, 0, sizeof(s_timers));
  s_initialized = true;
  taskEXIT_CRITICAL(&init_mux);

  esp_reset_reason_t reason = esp_reset_reason();
  ESP_LOGI(TAG, "✅ 页面运行时初始化完成 reset=%d(%s)", (int)reason,
           reset_reason_name(reason));
}

void app_page_runtime_page_enter(app_page_t page) {
  if (!valid_page(page)) {
    return;
  }
  app_page_runtime_init();
  runtime_lock();
  s_page_states[page].stop_requested = false;
  s_page_states[page].enter_count++;
  runtime_unlock();
  ESP_LOGI(TAG, "🚀 页面运行时进入: %s",
           app_task_manager_page_name(page));
}

void app_page_runtime_page_request_stop(app_page_t page) {
  if (!valid_page(page)) {
    return;
  }
  app_page_runtime_init();
  runtime_lock();
  s_page_states[page].stop_requested = true;
  for (int i = 0; i < APP_PAGE_RUNTIME_MAX_TASKS; ++i) {
    if (s_tasks[i].used && s_tasks[i].page == page && s_tasks[i].ctx) {
      s_tasks[i].ctx->stop_requested = true;
    }
  }
  runtime_unlock();
}

bool app_page_runtime_page_should_stop(app_page_t page) {
  if (!valid_page(page)) {
    return true;
  }
  app_page_runtime_init();
  runtime_lock();
  bool stop = s_page_states[page].stop_requested;
  runtime_unlock();
  return stop;
}

bool app_page_runtime_task_should_stop(
    const app_page_task_context_t *task_ctx) {
  if (!task_ctx) {
    return true;
  }
  return task_ctx->stop_requested ||
         app_page_runtime_page_should_stop(task_ctx->page);
}

const char *app_page_runtime_task_name(
    const app_page_task_context_t *task_ctx) {
  return task_ctx && task_ctx->name ? task_ctx->name : "unknown";
}

bool app_page_runtime_lvgl_lock(uint32_t timeout_ms) {
  uint32_t wait_ms = timeout_ms == 0 ? 1 : timeout_ms;
  bool locked = lvgl_port_lock(wait_ms);
  if (!locked) {
    ESP_LOGW(TAG, "⚠️ LVGL 锁等待超时: timeout=%ums (实际=%ums)",
             (unsigned)timeout_ms, (unsigned)wait_ms);
  }
  return locked;
}

void app_page_runtime_lvgl_unlock(void) { lvgl_port_unlock(); }

esp_err_t app_page_runtime_lvgl_async_call(lv_async_cb_t cb, void *user_ctx) {
  if (!cb) {
    return ESP_ERR_INVALID_ARG;
  }
  if (!lvgl_port_lock(1000)) {
    ESP_LOGW(TAG, "⚠️ LVGL 异步调用等待锁超时: cb=%p", (void *)cb);
    return ESP_ERR_TIMEOUT;
  }
  lv_res_t ret = lv_async_call(cb, user_ctx);
  lvgl_port_unlock();
  if (ret != LV_RES_OK) {
    ESP_LOGW(TAG, "⚠️ LVGL 异步调用投递失败: cb=%p", (void *)cb);
    return ESP_ERR_NO_MEM;
  }
  return ESP_OK;
}

static int count_page_tasks_locked(app_page_t page) {
  int count = 0;
  for (int i = 0; i < APP_PAGE_RUNTIME_MAX_TASKS; ++i) {
    if (s_tasks[i].used && s_tasks[i].page == page) {
      count++;
    }
  }
  return count;
}

static int count_page_timers_locked(app_page_t page) {
  int count = 0;
  for (int i = 0; i < APP_PAGE_RUNTIME_MAX_TIMERS; ++i) {
    if (s_timers[i].used && s_timers[i].page == page) {
      count++;
    }
  }
  return count;
}

static void unregister_task(app_page_task_context_t *ctx) {
  if (!ctx) {
    return;
  }
  runtime_lock();
  for (int i = 0; i < APP_PAGE_RUNTIME_MAX_TASKS; ++i) {
    if (s_tasks[i].used && s_tasks[i].ctx == ctx) {
      s_tasks[i].used = false;
      s_tasks[i].wrapped = false;
      s_tasks[i].handle = NULL;
      s_tasks[i].ctx = NULL;
      s_tasks[i].name[0] = '\0';
      break;
    }
  }
  runtime_unlock();
}

static void task_trampoline(void *arg) {
  app_page_task_context_t *ctx = (app_page_task_context_t *)arg;
  if (!ctx) {
    vTaskDeleteWithCaps(NULL);
    return;
  }

  ctx->handle = xTaskGetCurrentTaskHandle();
  ctx->start_us = esp_timer_get_time();
  ESP_LOGI(TAG, "🧵 页面任务启动: page=%s task=%s stack_free=%u",
           app_task_manager_page_name(ctx->page), ctx->name,
           (unsigned)uxTaskGetStackHighWaterMark(NULL));

  if (ctx->task_fn) {
    ctx->task_fn(ctx, ctx->user_ctx);
  }

  int64_t cost_ms = (esp_timer_get_time() - ctx->start_us) / 1000;
  ESP_LOGI(TAG, "🧹 页面任务退出: page=%s task=%s cost=%lldms stack_free=%u",
           app_task_manager_page_name(ctx->page), ctx->name,
           (long long)cost_ms,
           (unsigned)uxTaskGetStackHighWaterMark(NULL));

  unregister_task(ctx);
  free(ctx);
  vTaskDeleteWithCaps(NULL);
}

esp_err_t app_page_runtime_start_task(app_page_t page, const char *name,
                                      app_page_runtime_task_fn_t task_fn,
                                      void *user_ctx, uint32_t stack_bytes,
                                      UBaseType_t priority,
                                      UBaseType_t memory_caps,
                                      TaskHandle_t *out_handle) {
  if (!valid_page(page) || !name || !task_fn || stack_bytes == 0) {
    return ESP_ERR_INVALID_ARG;
  }
  app_page_runtime_init();

  app_page_task_context_t *ctx =
      (app_page_task_context_t *)calloc(1, sizeof(app_page_task_context_t));
  if (!ctx) {
    ESP_LOGE(TAG, "❌ 页面任务上下文分配失败: %s", name);
    return ESP_ERR_NO_MEM;
  }
  ctx->page = page;
  ctx->name = name;
  ctx->task_fn = task_fn;
  ctx->user_ctx = user_ctx;
  ctx->stop_requested = false;

  int slot = -1;
  runtime_lock();
  for (int i = 0; i < APP_PAGE_RUNTIME_MAX_TASKS; ++i) {
    if (!s_tasks[i].used) {
      slot = i;
      s_tasks[i].used = true;
      s_tasks[i].wrapped = true;
      s_tasks[i].page = page;
      s_tasks[i].ctx = ctx;
      strncpy(s_tasks[i].name, name, sizeof(s_tasks[i].name) - 1);
      s_tasks[i].name[sizeof(s_tasks[i].name) - 1] = '\0';
      break;
    }
  }
  runtime_unlock();

  if (slot < 0) {
    free(ctx);
    ESP_LOGE(TAG, "❌ 页面任务槽已满: %s", name);
    return ESP_ERR_NO_MEM;
  }

  TaskHandle_t handle = NULL;
  BaseType_t ok = xTaskCreateWithCaps(task_trampoline, name, stack_bytes, ctx,
                                      priority, &handle, memory_caps);
  if (ok != pdPASS) {
    runtime_lock();
    s_tasks[slot].used = false;
    s_tasks[slot].wrapped = false;
    s_tasks[slot].ctx = NULL;
    s_tasks[slot].handle = NULL;
    runtime_unlock();
    free(ctx);
    ESP_LOGE(TAG, "❌ 页面任务创建失败: page=%s task=%s",
             app_task_manager_page_name(page), name);
    return ESP_ERR_NO_MEM;
  }

  ctx->handle = handle;
  runtime_lock();
  s_tasks[slot].handle = handle;
  runtime_unlock();
  if (out_handle) {
    *out_handle = handle;
  }
  ESP_LOGI(TAG, "✅ 页面任务已托管: page=%s task=%s prio=%u stack=%u",
           app_task_manager_page_name(page), name, (unsigned)priority,
           (unsigned)stack_bytes);
  return ESP_OK;
}

esp_err_t app_page_runtime_track_task(app_page_t page, const char *name,
                                      TaskHandle_t handle) {
  if (!valid_page(page) || !name || !handle) {
    return ESP_ERR_INVALID_ARG;
  }
  app_page_runtime_init();

  runtime_lock();
  for (int i = 0; i < APP_PAGE_RUNTIME_MAX_TASKS; ++i) {
    if (s_tasks[i].used && s_tasks[i].handle == handle) {
      runtime_unlock();
      return ESP_OK;
    }
  }

  for (int i = 0; i < APP_PAGE_RUNTIME_MAX_TASKS; ++i) {
    if (!s_tasks[i].used) {
      s_tasks[i].used = true;
      s_tasks[i].wrapped = false;
      s_tasks[i].page = page;
      s_tasks[i].handle = handle;
      s_tasks[i].ctx = NULL;
      strncpy(s_tasks[i].name, name, sizeof(s_tasks[i].name) - 1);
      s_tasks[i].name[sizeof(s_tasks[i].name) - 1] = '\0';
      runtime_unlock();
      ESP_LOGI(TAG, "🧵 页面外部任务已登记: page=%s task=%s",
               app_task_manager_page_name(page), name);
      return ESP_OK;
    }
  }
  runtime_unlock();

  ESP_LOGW(TAG, "⚠️ 页面外部任务登记失败，任务槽已满: page=%s task=%s",
           app_task_manager_page_name(page), name);
  return ESP_ERR_NO_MEM;
}

void app_page_runtime_untrack_task(TaskHandle_t handle) {
  if (!handle) {
    return;
  }
  app_page_runtime_init();
  runtime_lock();
  for (int i = 0; i < APP_PAGE_RUNTIME_MAX_TASKS; ++i) {
    if (s_tasks[i].used && s_tasks[i].handle == handle) {
      ESP_LOGI(TAG, "🧹 页面外部任务已注销: page=%s task=%s",
               app_task_manager_page_name(s_tasks[i].page),
               s_tasks[i].name[0] ? s_tasks[i].name : "unknown");
      s_tasks[i].used = false;
      s_tasks[i].wrapped = false;
      s_tasks[i].handle = NULL;
      s_tasks[i].ctx = NULL;
      s_tasks[i].name[0] = '\0';
      break;
    }
  }
  runtime_unlock();
}

void app_page_runtime_untrack_current_task(void) {
  app_page_runtime_untrack_task(xTaskGetCurrentTaskHandle());
}

lv_timer_t *app_page_runtime_timer_create(app_page_t page, lv_timer_cb_t cb,
                                          uint32_t period_ms, void *user_ctx) {
  if (!valid_page(page) || !cb || period_ms == 0) {
    return NULL;
  }
  app_page_runtime_init();
  lv_timer_t *timer = lv_timer_create(cb, period_ms, user_ctx);
  if (!timer) {
    ESP_LOGE(TAG, "❌ 页面 timer 创建失败: page=%s",
             app_task_manager_page_name(page));
    return NULL;
  }

  bool registered = false;
  runtime_lock();
  for (int i = 0; i < APP_PAGE_RUNTIME_MAX_TIMERS; ++i) {
    if (!s_timers[i].used) {
      s_timers[i].used = true;
      s_timers[i].page = page;
      s_timers[i].timer = timer;
      registered = true;
      break;
    }
  }
  runtime_unlock();

  if (!registered) {
    ESP_LOGW(TAG, "⚠️ 页面 timer 槽已满，仍保留 timer: page=%s",
             app_task_manager_page_name(page));
  } else {
    ESP_LOGI(TAG, "⏱️ 页面 timer 已托管: page=%s period=%ums",
             app_task_manager_page_name(page), (unsigned)period_ms);
  }
  return timer;
}

void app_page_runtime_timer_delete(lv_timer_t **timer) {
  if (!timer || !*timer) {
    return;
  }
  app_page_runtime_init();
  lv_timer_t *target = *timer;
  runtime_lock();
  for (int i = 0; i < APP_PAGE_RUNTIME_MAX_TIMERS; ++i) {
    if (s_timers[i].used && s_timers[i].timer == target) {
      s_timers[i].used = false;
      s_timers[i].timer = NULL;
      break;
    }
  }
  runtime_unlock();
  lv_timer_delete(target);
  *timer = NULL;
}

static void delete_page_timers(app_page_t page) {
  lv_timer_t *pending[APP_PAGE_RUNTIME_MAX_TIMERS];
  int count = 0;
  runtime_lock();
  for (int i = 0; i < APP_PAGE_RUNTIME_MAX_TIMERS; ++i) {
    if (s_timers[i].used && s_timers[i].page == page) {
      pending[count++] = s_timers[i].timer;
      s_timers[i].used = false;
      s_timers[i].timer = NULL;
    }
  }
  runtime_unlock();

  for (int i = 0; i < count; ++i) {
    if (pending[i]) {
      lv_timer_delete(pending[i]);
    }
  }
  if (count > 0) {
    ESP_LOGI(TAG, "⏱️ 页面 timer 统一释放: page=%s count=%d",
             app_task_manager_page_name(page), count);
  }
}

void app_page_runtime_page_finish_exit(app_page_t page, uint32_t timeout_ms) {
  if (!valid_page(page)) {
    return;
  }
  app_page_runtime_init();
  app_page_runtime_page_request_stop(page);
  delete_page_timers(page);

  const TickType_t step_ticks = pdMS_TO_TICKS(20);
  uint32_t waited_ms = 0;
  while (true) {
    runtime_lock();
    int tasks = count_page_tasks_locked(page);
    runtime_unlock();
    if (tasks == 0 || waited_ms >= timeout_ms) {
      break;
    }
    vTaskDelay(step_ticks);
    waited_ms += 20;
  }

  runtime_lock();
  int left_tasks = count_page_tasks_locked(page);
  int left_timers = count_page_timers_locked(page);
  runtime_unlock();

  if (left_tasks || left_timers) {
    ESP_LOGW(TAG,
             "⚠️ 页面运行时退出未完全清空: page=%s tasks=%d timers=%d waited=%ums",
             app_task_manager_page_name(page), left_tasks, left_timers,
             (unsigned)waited_ms);
    runtime_lock();
    for (int i = 0; i < APP_PAGE_RUNTIME_MAX_TASKS; ++i) {
      if (s_tasks[i].used && s_tasks[i].page == page) {
        ESP_LOGW(TAG, "⚠️ 未退出任务: page=%s task=%s wrapped=%d",
                 app_task_manager_page_name(page),
                 s_tasks[i].name[0] ? s_tasks[i].name : "unknown",
                 s_tasks[i].wrapped ? 1 : 0);
      }
    }
    for (int i = 0; i < APP_PAGE_RUNTIME_MAX_TIMERS; ++i) {
      if (s_timers[i].used && s_timers[i].page == page) {
        ESP_LOGW(TAG, "⚠️ 未释放 timer: page=%s ptr=%p",
                 app_task_manager_page_name(page), (void *)s_timers[i].timer);
      }
    }
    runtime_unlock();
  } else {
    ESP_LOGI(TAG, "✅ 页面运行时已清空: page=%s waited=%ums",
             app_task_manager_page_name(page), (unsigned)waited_ms);
  }
  app_page_runtime_dump(page, "退出后");
}

void app_page_runtime_dump(app_page_t page, const char *stage) {
  if (!valid_page(page)) {
    return;
  }
  app_page_runtime_init();
  runtime_lock();
  int tasks = count_page_tasks_locked(page);
  int timers = count_page_timers_locked(page);
  runtime_unlock();

  ESP_LOGI(TAG,
           "📊 页面运行时统计[%s]: page=%s tasks=%d timers=%d 内部RAM=%u/%u PSRAM=%u/%u",
           stage ? stage : "-", app_task_manager_page_name(page), tasks,
           timers,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL |
                                             MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL |
                                                      MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM |
                                             MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM |
                                                      MALLOC_CAP_8BIT));
}
