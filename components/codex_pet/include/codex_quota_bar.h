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

/* 能量档位上限, 与 Codex 推理强度一一对应:
 * 0 无/极低, 1 轻度, 2 中, 3 高/持续, 4 极高, 5 Max, 6 Ultra。 */
#define CODEX_QUOTA_BAR_ENERGY_MAX 6

/* 能量档位驱动常驻动效: level 0 静态; 1..6 越高越快;
 * 仅 level 6 (Ultra) 换成狂暴配色. fast=倍速再提速 25%. */
void codex_quota_bar_set_energy(lv_obj_t *bar, int level, bool fast);

#ifdef __cplusplus
}
#endif
