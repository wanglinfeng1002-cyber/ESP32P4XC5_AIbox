// -*- coding: utf-8 -*-
// 🖥️ 小智主屏外壳。
//
// 形态对齐杰理 AC7923AF_XiaoZhi_AXS15260D_6_2in 的 app_lvgl_page：
//   ┌──────────────────────────────────────────────┐
//   │ 状态栏：左=状态文本   右=WiFi 图标 + HH:MM      │
//   ├──────────────┬───────────────────────────────┤
//   │ 表情面板      │ 聊天记录（可滚动气泡）           │
//   └──────────────┴───────────────────────────────┘
// 待机时整屏切换到翻页时钟层（ui_flip_clock）。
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

// 全部接口都必须在 LVGL 锁内调用（app_page_runtime_lvgl_lock）
esp_err_t xz_shell_create(void);

void xz_shell_set_state(xz_shell_state_t state);
void xz_shell_set_emotion(const char *emotion);
void xz_shell_add_message(bool from_user, const char *text);
void xz_shell_set_clock(const char *hhmm);
void xz_shell_set_wifi_bars(int bars);  // 0~4，-1 表示未连接

// 待机：整屏翻页时钟层。触摸任意处退出待机。
void xz_shell_enter_standby(void);
void xz_shell_exit_standby(void);
bool xz_shell_in_standby(void);

#ifdef __cplusplus
}
#endif
