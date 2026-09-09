// -*- coding: utf-8 -*-
// 🖥️ 小智主屏外壳。
//
// 布局/配色/尺寸逐项照抄杰理 AC7923AF_XiaoZhi_AXS15260D_6_2in 的
// app_lvgl_page.c（xiaozhi_ui_create / xz_ui_apply_theme / xz_chat_add）：
//   状态栏高 56、表情区宽 = 屏宽*36/100（1280 → 460）、聊天区透明底 pad16/row10、
//   聊天上限 40 条、无操作 20 秒回待机、配色由时钟主题驱动（bg/surface2/accent/subtext）。
//   开机即以"待机"姿态起步 —— 首页是翻页时钟，不是聊天三分栏。
//
// ⚠️ 已知偏差：杰理版表情用 Twemoji 64px 图片放大 4 倍（256px），本工程没有那套
//    图片素材，暂用文字表情占位（见 xz_shell.c 的 k_emotions）。
//
//   ┌────────────────────────────────────────────────┐
//   │ 状态栏 56：左=状态文本(accent)   右=HH:MM(subtext) │
//   ├──────────────┬─────────────────────────────────┤
//   │ 表情 460      │ 聊天记录 820（透明底，可滚动）      │
//   └──────────────┴─────────────────────────────────┘
//   待机时整屏切换到翻页时钟层（ui_flip_clock），开机即为此态。
//
// 与被废弃的旧框架的区别：这里只有一块常驻主屏 + 一个待机层，没有页面目录、
// 没有页面切换状态机、没有按页任务托管。
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  XZ_SHELL_IDLE = 0,   // 待机中
  XZ_SHELL_LISTENING,  // 聆听中
  XZ_SHELL_SPEAKING,   // 回答中
  XZ_SHELL_CONNECTING, // 连接中
} xz_shell_state_t;

// 触摸唤醒回调：点屏任意处触发（杰理版三个区都挂了 PRESSED/CLICKED）
typedef void (*xz_shell_wake_cb_t)(void);
void xz_shell_set_wake_cb(xz_shell_wake_cb_t cb);

// 全部接口都必须在 LVGL 锁内调用（app_page_runtime_lvgl_lock）
esp_err_t xz_shell_create(void);

void xz_shell_set_state(xz_shell_state_t state);
void xz_shell_set_emotion(const char *emotion);
void xz_shell_add_message(bool from_user, const char *text);
void xz_shell_set_clock(const char *hhmm);
// 待机：整屏翻页时钟层。触摸任意处退出待机。
void xz_shell_enter_standby(void);
void xz_shell_exit_standby(void);
bool xz_shell_in_standby(void);

#ifdef __cplusplus
}
#endif
