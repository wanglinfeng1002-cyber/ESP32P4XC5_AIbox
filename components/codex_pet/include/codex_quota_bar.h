/* SPDX-License-Identifier: Apache-2.0
 * 额度进度条: 横向渐变 + 按剩余量变色 + 缓动填充 + 更新时一道高光扫过。
 */
#pragma once

#include <stdbool.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 在 parent 内创建一条宽 100%、高 12 像素的进度条, 初始值 0. */
lv_obj_t *codex_quota_bar_create(lv_obj_t *parent);

/* 设置剩余百分比 (0-100): 缓动填充、按档位变色, 填充结束后高光扫过一次. */
void codex_quota_bar_set_value(lv_obj_t *bar, int value);

/* 能量档位驱动常驻动效: level 0 (minimal) 静态; 1..4 越高越快;
 * level 4 (xhigh/Ultra) 换成狂暴配色. fast=倍速再提速 25%. */
void codex_quota_bar_set_energy(lv_obj_t *bar, int level, bool fast);

#ifdef __cplusplus
}
#endif
