// -*- coding: utf-8 -*-
#include "app_page_registry.h"

#include <stdio.h>

#include "app_screen.h"
#include "app_task_manager.h"
#include "app_ui.h"
#include "app_ui_events.h"
#include "ai_chat_page.h"
#include "audio_spectrum_page.h"
#include "esp_log.h"
#include "lv_flip_clock.h"
#include "lv_main_menu.h"
#include "lvgl.h"
#include "provision_page.h"
#include "ui_stock_viewer.h"
#include "usb_device_app.h"
#include "usb_display.h"

static const char *TAG = "page_registry";

void app_page_registry_return_home(void *user_ctx) {
  LV_UNUSED(user_ctx);
  app_task_manager_request_switch(APP_PAGE_HOME);
}

static void page_home_enter(void *ctx) {
  LV_UNUSED(ctx);
  app_ui_events_set_home_active(true);
}

static void page_home_exit(void *ctx) {
  LV_UNUSED(ctx);
  app_ui_events_set_home_active(false);
}

static void page_flip_clock_enter(void *ctx) {
  LV_UNUSED(ctx);
  ui_flip_clock_create(objects.main ? objects.main : lv_screen_active());
  ui_flip_clock_show();
}

static void page_flip_clock_exit(void *ctx) {
  LV_UNUSED(ctx);
  ui_flip_clock_hide();
  ui_flip_clock_destroy();
}

static void page_stock_enter(void *ctx) {
  LV_UNUSED(ctx);
  ui_stock_viewer_create(objects.main ? objects.main : lv_screen_active());
  ui_stock_viewer_show();
}

static void page_stock_exit(void *ctx) {
  LV_UNUSED(ctx);
  ui_stock_viewer_destroy();
}

static void page_game_enter(void *ctx) {
  LV_UNUSED(ctx);
  ui_main_menu_set_home_cb(app_page_registry_return_home, NULL);
  ui_main_menu_create(lv_layer_top());
}

static void page_game_exit(void *ctx) {
  LV_UNUSED(ctx);
  app_destroy_current_screen();
}

static void page_ai_chat_enter(void *ctx) {
  LV_UNUSED(ctx);
  ai_chat_page_enter(objects.main ? objects.main : lv_screen_active());
}

static void page_ai_chat_exit(void *ctx) {
  LV_UNUSED(ctx);
  ai_chat_page_exit();
}

static void page_audio_spectrum_enter(void *ctx) {
  LV_UNUSED(ctx);
  audio_spectrum_page_enter(objects.main ? objects.main : lv_screen_active());
}

static void page_audio_spectrum_exit(void *ctx) {
  LV_UNUSED(ctx);
  audio_spectrum_page_exit();
}

static void page_secondary_display_enter(void *ctx) {
  LV_UNUSED(ctx);
  lv_obj_t *parent = objects.main ? objects.main : lv_screen_active();
  esp_err_t display_err = usb_display_attach(parent);
  if (display_err != ESP_OK) {
    ESP_LOGE(TAG, "❌ USB 副屏页面创建失败: %s", esp_err_to_name(display_err));
    return;
  }
  esp_err_t usb_err = usb_device_app_init();
  if (usb_err != ESP_OK) {
    static char err_text[96];
    snprintf(err_text, sizeof(err_text), "USB 副屏设备栈启动失败: %s",
             esp_err_to_name(usb_err));
    usb_display_show_status(err_text);
    ESP_LOGE(TAG, "%s", err_text);
  }
}

static void page_secondary_display_exit(void *ctx) {
  LV_UNUSED(ctx);
  usb_device_app_stop_page();
  usb_display_detach();
}

typedef struct {
  app_page_t page;
  app_page_ops_t ops;
} page_registration_t;

static const page_registration_t s_page_registrations[] = {
    {APP_PAGE_HOME, {page_home_enter, page_home_exit, NULL}},
    {APP_PAGE_PROVISION, {provision_page_enter, provision_page_exit, NULL}},
    {APP_PAGE_FLIP_CLOCK, {page_flip_clock_enter, page_flip_clock_exit, NULL}},
    {APP_PAGE_STOCK, {page_stock_enter, page_stock_exit, NULL}},
    {APP_PAGE_GAME, {page_game_enter, page_game_exit, NULL}},
    {APP_PAGE_AI_CHAT, {page_ai_chat_enter, page_ai_chat_exit, NULL}},
    {APP_PAGE_AUDIO_SPECTRUM,
     {page_audio_spectrum_enter, page_audio_spectrum_exit, NULL}},
    {APP_PAGE_SECONDARY_DISPLAY,
     {page_secondary_display_enter, page_secondary_display_exit, NULL}},
};

void app_page_registry_init(void) {
  ui_flip_clock_set_back_cb(app_page_registry_return_home, NULL);
  ui_stock_viewer_set_back_cb(app_page_registry_return_home, NULL);
  ui_main_menu_set_home_cb(app_page_registry_return_home, NULL);
  ai_chat_page_set_back_cb(app_page_registry_return_home, NULL);
  audio_spectrum_page_set_back_cb(app_page_registry_return_home, NULL);
  usb_display_set_back_cb(app_page_registry_return_home, NULL);

  app_task_manager_init();
  for (size_t i = 0; i < sizeof(s_page_registrations) /
                             sizeof(s_page_registrations[0]);
       ++i) {
    ESP_ERROR_CHECK(app_task_manager_register_page(
        s_page_registrations[i].page, &s_page_registrations[i].ops));
  }
}
