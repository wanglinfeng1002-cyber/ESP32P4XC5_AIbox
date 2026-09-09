// -*- coding: utf-8 -*-
// 🧩 极简运行时。
//
// 原来的 app_page_runtime 是一整套页面生命周期机器（进入/退出/停止协商、按页
// 托管任务与定时器、跨页统计），配合 app_task_manager 的 8 页状态机使用。小智
// 形态只有一块常驻主屏 + 一个待机时钟层，不存在页面切换，那套机器整体废弃。
//
// 这里只保留三样真正还需要的东西：
//   1. LVGL 锁（所有 LVGL API 必须在锁内调用，否则与 esp_lvgl_port 渲染任务竞态）；
//   2. LVGL 定时器的建/删薄封装；
//   3. 任务登记接口的空实现——小智核心的 .cc 里有 11 处调用，保留签名可以让那些
//      文件一行不改地继续编译；单屏应用里任务与应用同生命周期，无需按页回收。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

// 仅为兼容既有调用点保留的标识，不再驱动任何页面切换逻辑
typedef enum {
  APP_PAGE_MAIN = 0,
  APP_PAGE_AI_CHAT,
  APP_PAGE_FLIP_CLOCK,
  APP_PAGE_PROVISION,
  APP_PAGE_MAX,
} app_page_t;

void app_page_runtime_init(void);

// 🔒 timeout_ms 为 0 时按“快速尝试”处理，避免误用 LVGL port 的无限等待语义
bool app_page_runtime_lvgl_lock(uint32_t timeout_ms);
void app_page_runtime_lvgl_unlock(void);
esp_err_t app_page_runtime_lvgl_async_call(lv_async_cb_t cb, void *user_ctx);

lv_timer_t *app_page_runtime_timer_create(app_page_t page, lv_timer_cb_t cb,
                                          uint32_t period_ms, void *user_ctx);
void app_page_runtime_timer_delete(lv_timer_t **timer);

// 兼容保留：单屏应用不做按页任务回收，全部为空实现
esp_err_t app_page_runtime_track_task(app_page_t page, const char *name,
                                      TaskHandle_t handle);
void app_page_runtime_untrack_task(TaskHandle_t handle);
void app_page_runtime_untrack_current_task(void);

#ifdef __cplusplus
}
#endif
