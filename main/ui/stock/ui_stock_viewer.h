// -*- coding: utf-8 -*-
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

void ui_stock_viewer_create(lv_obj_t * parent);
void ui_stock_viewer_destroy(void);
void ui_stock_viewer_add_stock(const char *code);
void ui_stock_viewer_show(void);
void ui_stock_viewer_hide(void);
void ui_stock_viewer_set_back_cb(void (*cb)(void *user_ctx), void *user_ctx);

#ifdef __cplusplus
}
#endif
