/* SPDX-License-Identifier: Apache-2.0
 * 额度进度条: 横向渐变 + 按剩余量变色 + 缓动填充 + 更新时一道高光扫过。
 */
#pragma once

#include <stdbool.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 在 parent 内创建一条宽 100%、高 8 像素的进度条, 初始值 0. */
lv_obj_t *codex_quota_bar_create(lv_obj_t *parent);

/* 设置剩余百分比 (0-100): 缓动填充、按档位变色, 填充结束后高光扫过一次. */
void codex_quota_bar_set_value(lv_obj_t *bar, int value);

/* 加速(倍速)模式: 开启后高光循环扫过 + 光点常驻漂移, 关闭恢复静态. */
void codex_quota_bar_set_boost(lv_obj_t *bar, bool on);

#ifdef __cplusplus
}
#endif
