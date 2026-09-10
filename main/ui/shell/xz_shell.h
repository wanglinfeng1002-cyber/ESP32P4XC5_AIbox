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
void xz_shell_set_status(xz_shell_state_t state, const char *text);
xz_shell_state_t xz_shell_state_from_status(const char *text);
void xz_shell_set_emotion(const char *emotion);
/* 直接指定图源（动态表情每帧都要换 dsc）。dsc 的生命周期由调用方负责，
   换表情前必须先用新的 dsc 覆盖，否则控件会留着已释放的指针。 */
void xz_shell_set_emotion_image(const lv_image_dsc_t *dsc);
void xz_shell_add_message(xz_shell_role_t role, const char *text);
void xz_shell_clear_messages(void);
void xz_shell_end_bot_turn(void);
void xz_shell_set_clock(const char *hhmm);
void xz_shell_enter_standby(void);
void xz_shell_exit_standby(void);
bool xz_shell_in_standby(void);
