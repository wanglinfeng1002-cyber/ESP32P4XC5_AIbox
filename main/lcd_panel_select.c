// -*- coding: utf-8 -*-
// 按 menuconfig 的选择返回面板描述符。加新屏只需在这里多一个分支。

#include "lcd_panel.h"

#include "esp_log.h"

#include <stdbool.h>
#include "sdkconfig.h"

static const char *TAG = "lcd_panel";

const lcd_panel_desc_t *lcd_panel_get_selected(void)
{
#if CONFIG_PANEL_ST7701_2_76IN
    const lcd_panel_desc_t *desc = &lcd_panel_st7701_2_76in;
#else
    const lcd_panel_desc_t *desc = &lcd_panel_st7703_4in;
#endif
    static bool logged = false;
    if (!logged) {
        logged = true;
        ESP_LOGI(TAG, "选中面板：%s（%ux%u）", desc->name, desc->h_res, desc->v_res);
    }
    return desc;
}
