/* SPDX-License-Identifier: Apache-2.0 */

#include "codex_feed.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "codex_feed";

#define MAX_CARDS 12

typedef struct {
    const char *title;
    const char *icon;       /* utf-8 字符串, 在卡片内显示 */
    uint32_t icon_bg;       /* 圆角背景色 */
    uint32_t title_color;
} kind_style_t;

static const kind_style_t k_styles[] = {
    [CODEX_FEED_USER]       = {"你",      "U", 0x6B7280, 0x111827},
    [CODEX_FEED_AGENT]      = {"Codex",   "C", 0x2563EB, 0x2563EB},
    [CODEX_FEED_TOOL]       = {"工具",    "T", 0x7C3AED, 0x7C3AED},
    [CODEX_FEED_TASK_START] = {"任务",    ">", 0x10B981, 0x059669},
    [CODEX_FEED_TASK_DONE]  = {"完成",    "✓", 0x10B981, 0x059669},
    [CODEX_FEED_FAILED]     = {"出错",    "!", 0xEF4444, 0xDC2626},
};

/* 兜底时间戳: PC 端未传 time 字段时显示设备运行时长 HH:MM, 超 99h 显示 "99h+" 提示不再可靠. */
static void fmt_uptime(char *out, size_t n) {
    int64_t us = esp_timer_get_time();
    unsigned sec = (unsigned)(us / 1000000);
    unsigned hh = sec / 3600;
    if (hh > 99u) {
        snprintf(out, n, "99h+");
        return;
    }
    snprintf(out, n, "%02u:%02u", hh, (sec / 60) % 60u);
}

lv_obj_t *codex_feed_create(lv_obj_t *parent) {
    lv_obj_t *col = lv_obj_create(parent);
    lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(col, 0, 0);
    lv_obj_set_style_pad_all(col, 0, 0);
    lv_obj_clear_flag(col, LV_OBJ_FLAG_SCROLLABLE);

    /* 顶部标题栏 */
    lv_obj_t *hdr = lv_obj_create(col);
    lv_obj_set_size(hdr, LV_PCT(100), 40);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(hdr, 0, 0);
    lv_obj_set_style_pad_all(hdr, 4, 0);
    lv_obj_set_style_pad_column(hdr, 8, 0);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *title_icon = lv_obj_create(hdr);
    lv_obj_set_size(title_icon, 28, 28);
    lv_obj_set_style_radius(title_icon, 8, 0);
    lv_obj_set_style_bg_color(title_icon, lv_color_hex(0x2563EB), 0);
    lv_obj_set_style_bg_opa(title_icon, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(title_icon, 0, 0);
    lv_obj_set_style_pad_all(title_icon, 0, 0);
    lv_obj_clear_flag(title_icon, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title_icon_text = lv_label_create(title_icon);
    lv_label_set_text(title_icon_text, "M");
    lv_obj_set_style_text_color(title_icon_text, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(title_icon_text);

    lv_obj_t *title = lv_label_create(hdr);
    lv_label_set_text(title, "消息中心");
    lv_obj_set_style_text_color(title, lv_color_hex(0x111827), 0);

    /* 列表区 (可滚动) */
    lv_obj_t *list = lv_obj_create(col);
    lv_obj_set_size(list, LV_PCT(100), 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_row(list, 10, 0);
    lv_obj_set_style_pad_all(list, 4, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);

    /* col 自身竖排, hdr 固定高 + list 撑满剩余 */
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_grow(list, 1);
    lv_obj_set_user_data(col, list);  /* list 保存在 col 的 user_data */

    ESP_LOGI(TAG, "✅ 消息流已创建");
    return col;
}

void codex_feed_add_project(lv_obj_t *feed, codex_feed_kind_t kind,
                            const char *title, const char *body,
                            const char *time_text, const char *icon_text,
                            uint32_t icon_bg) {
    if (!feed) return;
    if (kind > CODEX_FEED_FAILED) kind = CODEX_FEED_AGENT;
    lv_obj_t *list = lv_obj_get_user_data(feed);
    if (!list) return;
    const kind_style_t *st = &k_styles[kind];
    const char *shown_icon = icon_text && icon_text[0] ? icon_text : st->icon;
    uint32_t shown_icon_bg = icon_bg ? icon_bg : st->icon_bg;
    uint32_t shown_title_color = icon_bg ? icon_bg : st->title_color;
    char ts[8];
    const char *shown_time = time_text;
    if (!shown_time || !shown_time[0]) {
        fmt_uptime(ts, sizeof(ts));
        shown_time = ts;
    }

    /* 超过上限就先删最老 */
    while (lv_obj_get_child_count(list) >= MAX_CARDS) {
        lv_obj_delete(lv_obj_get_child(list, (int32_t)lv_obj_get_child_count(list) - 1));
    }

    lv_obj_t *card = lv_obj_create(list);
    lv_obj_set_size(card, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_radius(card, 14, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0xE5E7EB), 0);
    lv_obj_set_style_shadow_width(card, 8, 0);
    lv_obj_set_style_shadow_opa(card, LV_OPA_20, 0);
    lv_obj_set_style_shadow_color(card, lv_color_hex(0x93C5FD), 0);
    lv_obj_set_style_pad_all(card, 12, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_column(card, 12, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    /* 左侧图标方块 */
    lv_obj_t *icon = lv_obj_create(card);
    lv_obj_set_size(icon, 44, 44);
    lv_obj_set_style_radius(icon, 10, 0);
    lv_obj_set_style_bg_color(icon, lv_color_hex(shown_icon_bg), 0);
    lv_obj_set_style_bg_opa(icon, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(icon, 0, 0);
    lv_obj_set_style_pad_all(icon, 0, 0);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *icon_lbl = lv_label_create(icon);
    lv_label_set_text(icon_lbl, shown_icon);
    lv_obj_set_style_text_color(icon_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(icon_lbl);

    /* 中间文本列 (撑满剩余宽度) */
    lv_obj_t *text_col = lv_obj_create(card);
    lv_obj_set_style_bg_opa(text_col, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(text_col, 0, 0);
    lv_obj_set_style_pad_all(text_col, 0, 0);
    lv_obj_set_height(text_col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(text_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(text_col, 4, 0);
    lv_obj_set_flex_grow(text_col, 1);
    lv_obj_clear_flag(text_col, LV_OBJ_FLAG_SCROLLABLE);

    /* 首行: 项目名占满剩余宽度, 时间戳固定宽度并禁止换行. */
    lv_obj_t *meta_row = lv_obj_create(text_col);
    lv_obj_set_width(meta_row, LV_PCT(100));
    lv_obj_set_height(meta_row, 24);
    lv_obj_set_style_bg_opa(meta_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(meta_row, 0, 0);
    lv_obj_set_style_pad_all(meta_row, 0, 0);
    lv_obj_set_style_pad_right(meta_row, 16, 0);
    lv_obj_set_style_pad_column(meta_row, 10, 0);
    lv_obj_set_flex_flow(meta_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(meta_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(meta_row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *t = lv_label_create(meta_row);
    lv_obj_set_width(t, 0);
    lv_obj_set_height(t, 24);
    lv_obj_set_flex_grow(t, 1);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_label_set_text(t, title && title[0] ? title : st->title);
    lv_obj_set_style_text_color(t, lv_color_hex(shown_title_color), 0);

    lv_obj_t *time_lbl = lv_label_create(meta_row);
    lv_obj_set_size(time_lbl, 68, 24);
    lv_label_set_long_mode(time_lbl, LV_LABEL_LONG_CLIP);
    lv_label_set_text(time_lbl, shown_time);
    lv_obj_set_style_text_align(time_lbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_color(time_lbl, lv_color_hex(0x9CA3AF), 0);

    if (body && body[0]) {
        lv_obj_t *body_box = lv_obj_create(text_col);
        lv_obj_set_width(body_box, LV_PCT(100));
        lv_obj_set_height(body_box, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(body_box, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(body_box, 0, 0);
        lv_obj_set_style_pad_top(body_box, 0, 0);
        lv_obj_set_style_pad_bottom(body_box, 0, 0);
        lv_obj_set_style_pad_right(body_box, 0, 0);
        lv_obj_set_style_pad_left(body_box, 8, 0);
        lv_obj_clear_flag(body_box, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *b = lv_label_create(body_box);
        lv_obj_set_width(b, LV_PCT(100));
        lv_label_set_long_mode(b, LV_LABEL_LONG_WRAP);
        lv_label_set_text(b, body);
        lv_obj_set_style_text_color(b, lv_color_hex(0x4B5563), 0);
    }

    /* 新卡片插到顶部 */
    lv_obj_move_to_index(card, 0);
    lv_obj_scroll_to_view(card, LV_ANIM_ON);
    ESP_LOGI(TAG, "✅ 消息卡片已添加 kind=%d count=%" PRIu32
             " time=%s icon=%s color=0x%06" PRIX32 " title=%s",
             (int)kind, (uint32_t)lv_obj_get_child_count(list),
             shown_time, shown_icon, shown_icon_bg,
             title && title[0] ? title : st->title);
}

void codex_feed_add_with_time(lv_obj_t *feed, codex_feed_kind_t kind,
                              const char *title, const char *body,
                              const char *time_text) {
    codex_feed_add_project(feed, kind, title, body, time_text, NULL, 0);
}

void codex_feed_add(lv_obj_t *feed, codex_feed_kind_t kind,
                    const char *title, const char *body) {
    codex_feed_add_with_time(feed, kind, title, body, NULL);
}
