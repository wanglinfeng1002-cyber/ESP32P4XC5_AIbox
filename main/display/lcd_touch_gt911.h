#pragma once

#include <stdbool.h>

#include "lcd_panel.h"

void lcd_touch_gt911_attach(lv_display_t *disp, const lcd_touch_pins_t *pins,
                            uint32_t h_res, uint32_t v_res);

void lcd_touch_gt911_attach_ex(lv_display_t *disp, const lcd_touch_pins_t *pins,
                               uint32_t h_res, uint32_t v_res, bool mirror_x, bool mirror_y);
