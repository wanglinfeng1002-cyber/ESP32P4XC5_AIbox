#pragma once

#include <stdint.h>
#include "lvgl.h"

typedef bool (*gx610_backlight_cb_t)(uint8_t percent);

void gx610_dock_show(lv_display_t *display, const uint8_t *icons,
                     gx610_backlight_cb_t set_backlight);
