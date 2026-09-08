// -*- coding: utf-8 -*-
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "app_task_manager.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct app_page_task_context app_page_task_context_t;
typedef void (*app_page_runtime_task_fn_t)(app_page_task_context_t *task_ctx,
                                           void *user_ctx);

void app_page_runtime_init(void);
void app_page_runtime_page_enter(app_page_t page);
void app_page_runtime_page_request_stop(app_page_t page);
void app_page_runtime_page_finish_exit(app_page_t page, uint32_t timeout_ms);
bool app_page_runtime_page_should_stop(app_page_t page);

esp_err_t app_page_runtime_start_task(app_page_t page, const char *name,
                                      app_page_runtime_task_fn_t task_fn,
                                      void *user_ctx, uint32_t stack_bytes,
                                      UBaseType_t priority,
                                      UBaseType_t memory_caps,
                                      TaskHandle_t *out_handle);
esp_err_t app_page_runtime_track_task(app_page_t page, const char *name,
                                      TaskHandle_t handle);
void app_page_runtime_untrack_task(TaskHandle_t handle);
void app_page_runtime_untrack_current_task(void);
bool app_page_runtime_task_should_stop(
    const app_page_task_context_t *task_ctx);
const char *app_page_runtime_task_name(
    const app_page_task_context_t *task_ctx);

// 🔒 timeout_ms 为 0 时按“快速尝试”处理，避免误用 LVGL port 的无限等待语义。
bool app_page_runtime_lvgl_lock(uint32_t timeout_ms);
void app_page_runtime_lvgl_unlock(void);
esp_err_t app_page_runtime_lvgl_async_call(lv_async_cb_t cb, void *user_ctx);

lv_timer_t *app_page_runtime_timer_create(app_page_t page, lv_timer_cb_t cb,
                                          uint32_t period_ms, void *user_ctx);
void app_page_runtime_timer_delete(lv_timer_t **timer);

void app_page_runtime_dump(app_page_t page, const char *stage);

#ifdef __cplusplus
}
#endif
