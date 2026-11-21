// -*- coding: utf-8 -*-
#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "lvgl.h"
typedef enum {
    XZ_SHELL_IDLE, XZ_SHELL_LISTENING, XZ_SHELL_SPEAKING,
    XZ_SHELL_CONNECTING, XZ_SHELL_ERROR
} xz_shell_state_t;
typedef enum { XZ_ROLE_USER, XZ_ROLE_ASSISTANT, XZ_ROLE_SYSTEM } xz_shell_role_t;
typedef void (*xz_shell_wake_cb_t)(void);
// 全部接口在 LVGL 线程调用。跨任务消息由应用队列转交。
esp_err_t xz_shell_create(void);
void xz_shell_set_wake_cb(xz_shell_wake_cb_t cb);
void xz_shell_set_home_cb(xz_shell_wake_cb_t cb);
// 多应用桌面联动：当小智进入聆听/说话或返回待机时通知页面管理器自动切页
void xz_shell_set_auto_page_cb(xz_shell_wake_cb_t on_chat_active,
                               xz_shell_wake_cb_t on_chat_idle);
void xz_shell_set_clock_visible(bool visible);
void xz_shell_set_chat_active(bool active);
void xz_shell_set_status(xz_shell_state_t state, const char *text);
xz_shell_state_t xz_shell_state_from_status(const char *text);
typedef const lv_image_dsc_t *(*xz_emotion_resolver_t)(const char *name, void *context);
void xz_shell_set_emotion_resolver(xz_emotion_resolver_t resolver, void *context);
void xz_shell_set_emotion(const char *emotion);
// 图源在显示期间由调用方持有。
void xz_shell_set_emotion_image(const lv_image_dsc_t *dsc);
void xz_shell_add_message(xz_shell_role_t role, const char *text);
void xz_shell_clear_messages(void);
void xz_shell_end_bot_turn(void);
void xz_shell_set_clock(const char *hhmm);
void xz_shell_enter_standby(void);
void xz_shell_exit_standby(void);
bool xz_shell_in_standby(void);
