/* SPDX-License-Identifier: Apache-2.0
 * Codex 消息流: 右侧可滚动卡片列表, 每条 = 图标 + 标题 + 正文 + 时间.
 */
#pragma once

#include <stdint.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CODEX_FEED_USER = 0,
    CODEX_FEED_AGENT,
    CODEX_FEED_TOOL,
    CODEX_FEED_TASK_START,
    CODEX_FEED_TASK_DONE,
    CODEX_FEED_FAILED,
} codex_feed_kind_t;

lv_obj_t *codex_feed_create(lv_obj_t *parent);

/* 在顶部插入一条新消息. title 可 NULL (自动按 kind 推断). */
void codex_feed_add(lv_obj_t *feed, codex_feed_kind_t kind,
                    const char *title, const char *body);

/* 在顶部插入一条新消息, 优先显示上位机传入的本地时间. */
void codex_feed_add_with_time(lv_obj_t *feed, codex_feed_kind_t kind,
                              const char *title, const char *body,
                              const char *time_text);

/* 在顶部插入一条新消息, 并允许上位机指定项目图标和颜色. */
void codex_feed_add_project(lv_obj_t *feed, codex_feed_kind_t kind,
                            const char *title, const char *body,
                            const char *time_text, const char *icon_text,
                            uint32_t icon_bg);

#ifdef __cplusplus
}
#endif
