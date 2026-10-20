#pragma once

#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define LCD_TOUCH_ERROR_RELEASE_MS 300

typedef struct {
    TickType_t error_since;
    bool pending;
} lcd_touch_recovery_t;

static inline void lcd_touch_recovery_mark_error(lcd_touch_recovery_t *state)
{
    if (!state->pending) {
        state->error_since = xTaskGetTickCount();
        state->pending = true;
    }
}

static inline void lcd_touch_recovery_mark_valid(lcd_touch_recovery_t *state)
{
    state->pending = false;
}

// 仅异常后计时；控制器正常静止时可能不报点，不能按空闲时间释放长按。
static inline bool lcd_touch_recovery_expired(lcd_touch_recovery_t *state)
{
    if (state->pending &&
        (TickType_t)(xTaskGetTickCount() - state->error_since) >=
            pdMS_TO_TICKS(LCD_TOUCH_ERROR_RELEASE_MS)) {
        state->pending = false;
        return true;
    }
    return false;
}
