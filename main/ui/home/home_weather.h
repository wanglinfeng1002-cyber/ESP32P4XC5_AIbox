// -*- coding: utf-8 -*-
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void home_weather_restore_status_fonts(void);
void home_weather_clock_init(void);
void home_weather_clock_refresh_now(void);
void home_weather_set_active(bool active);
void home_weather_time_service_start_once(void);
void home_weather_start_services_once(void);

#ifdef __cplusplus
}
#endif
