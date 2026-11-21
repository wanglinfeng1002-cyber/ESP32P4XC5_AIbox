// -*- coding: utf-8 -*-
#pragma once

#include <stdbool.h>
#include <time.h>
#include "esp_err.h"
#include "lvgl.h"
#include "home_weather.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t desktop_home_create(lv_obj_t *parent);
void desktop_home_set_visible(bool visible);
bool desktop_home_is_visible(void);
void desktop_home_set_clock(const char *hhmm, const struct tm *local_time);
void desktop_home_set_weather(const home_weather_t *weather, bool stale);
void desktop_home_set_notice(const char *title, const char *detail);

#ifdef __cplusplus
}
#endif
