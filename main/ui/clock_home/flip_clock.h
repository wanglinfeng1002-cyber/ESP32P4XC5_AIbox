// -*- coding: utf-8 -*-
#pragma once
#include "lvgl.h"
typedef struct flip_clock flip_clock_t;
typedef struct {
    uint32_t bg, surface, surface2, text, subtext, accent;
    const char *name;
} flip_theme_colors_t;
typedef enum {
    FLIP_ACTION_CHAT, FLIP_ACTION_WIFI, FLIP_ACTION_VOLUME,
    FLIP_ACTION_BRIGHTNESS, FLIP_ACTION_THEME
} flip_action_t;
// 全部接口由 LVGL 线程调用；硬件和 NVS 操作交给 action 回调的工作任务。
void flip_clock_set_action_cb(void (*cb)(flip_action_t, int));
void flip_clock_set_initial_theme(int index);
void flip_clock_set_control_values(int volume, int brightness);
flip_clock_t *flip_clock_create(lv_obj_t *parent);
void flip_clock_delete(flip_clock_t *clock);
void flip_clock_set_visible(flip_clock_t *clock, int visible);
void flip_clock_sync_now(flip_clock_t *clock, int animate);
void flip_clock_get_theme_colors(flip_theme_colors_t *out);
void flip_clock_set_theme_changed_cb(void (*cb)(void));
void flip_clock_set_theme(flip_clock_t *clock, int index);
int flip_clock_get_theme(flip_clock_t *clock);
void flip_clock_set_weather(flip_clock_t *, const char *, const char *, const char *, const char *);
void flip_clock_set_calendar(flip_clock_t *, const char *, const char *, const char *, const char *);
void flip_clock_set_wifi_level(int level);
void flip_clock_set_notice(const char *title, const char *detail);
void flip_clock_show_notice_details(void);
void flip_clock_show_reminder_alert(const char *text);
