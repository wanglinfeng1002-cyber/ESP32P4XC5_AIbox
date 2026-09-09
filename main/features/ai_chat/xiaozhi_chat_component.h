// -*- coding: utf-8 -*-
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*xiaozhi_chat_status_cb_t)(const char *text, void *user_ctx);
typedef void (*xiaozhi_chat_message_cb_t)(const char *role, const char *text,
                                          void *user_ctx);
typedef void (*xiaozhi_chat_exit_cb_t)(void *user_ctx);
typedef void (*xiaozhi_chat_emotion_cb_t)(const char *emotion, void *user_ctx);
typedef void (*xiaozhi_chat_turn_end_cb_t)(void *user_ctx);

typedef struct {
  xiaozhi_chat_status_cb_t status_cb;
  xiaozhi_chat_message_cb_t message_cb;
  xiaozhi_chat_exit_cb_t exit_cb;
  xiaozhi_chat_emotion_cb_t emotion_cb;
  xiaozhi_chat_turn_end_cb_t turn_end_cb;
  void *user_ctx;
} xiaozhi_chat_component_config_t;

esp_err_t xiaozhi_chat_component_start(
    const xiaozhi_chat_component_config_t *config);
void xiaozhi_chat_component_stop(void);
void xiaozhi_chat_component_stop_async(void);
bool xiaozhi_chat_component_is_running(void);
esp_err_t xiaozhi_chat_component_start_listening(void);
esp_err_t xiaozhi_chat_component_start_auto_listening(void);
void xiaozhi_chat_component_stop_listening(void);
esp_err_t xiaozhi_chat_component_abort_speaking(void);
// 0 到 100；未启动音频时保存目标值，首次开启扬声器时应用。
esp_err_t xiaozhi_chat_component_set_volume(int volume);

#ifdef __cplusplus
}
#endif
