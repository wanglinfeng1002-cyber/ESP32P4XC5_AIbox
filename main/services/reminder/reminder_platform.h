#pragma once
#include <stdint.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef SemaphoreHandle_t OS_MUTEX;
struct sys_time { int year, month, day, hour, min, sec; };
#define CFG_XZ_REMINDERS 1
static inline void os_mutex_create(OS_MUTEX *m) { *m = xSemaphoreCreateMutex(); configASSERT(*m); }
static inline void os_mutex_pend(OS_MUTEX *m, int timeout) { (void)timeout; xSemaphoreTake(*m, portMAX_DELAY); }
static inline void os_mutex_post(OS_MUTEX *m) { xSemaphoreGive(*m); }
int xiaozhi_time_get(struct sys_time *st);
int syscfg_write(int id, const void *data, int length);
int syscfg_read(int id, void *data, int length);
int sys_timer_add(void *arg, void (*callback)(void *), int milliseconds);
