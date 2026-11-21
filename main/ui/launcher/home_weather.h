#pragma once

#include <stdbool.h>

typedef struct {
    char city[80];
    char condition[64];
    char report_time[12];
    int temperature;
} home_weather_t;

#ifdef __cplusplus
extern "C" {
#endif

// 由首页所在的 LVGL 线程轮询；allow_fetch 仅在桌面首页空闲时置 true，避免与语音/股市抢占内部 SRAM。
void home_weather_poll(bool connected, bool allow_fetch);

#ifdef __cplusplus
}
#endif
