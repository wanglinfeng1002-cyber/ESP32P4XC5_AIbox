// -*- coding: utf-8 -*-
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  APP_PAGE_HOME = 0,
  APP_PAGE_PROVISION,
  APP_PAGE_FLIP_CLOCK,
  APP_PAGE_STOCK,
  APP_PAGE_GAME,
  APP_PAGE_AI_CHAT,
  APP_PAGE_AUDIO_SPECTRUM,
  APP_PAGE_SECONDARY_DISPLAY,
  APP_PAGE_MAX,
} app_page_t;

typedef struct {
  void (*enter)(void *ctx);
  void (*exit)(void *ctx);
  void *ctx;
} app_page_ops_t;

void app_task_manager_init(void);
esp_err_t app_task_manager_register_page(app_page_t page,
                                         const app_page_ops_t *ops);
esp_err_t app_task_manager_switch(app_page_t page);
esp_err_t app_task_manager_request_switch(app_page_t page);
app_page_t app_task_manager_current_page(void);
const char *app_task_manager_page_name(app_page_t page);

#ifdef __cplusplus
}
#endif
