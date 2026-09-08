// -*- coding: utf-8 -*-
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

void ai_chat_page_enter(lv_obj_t *parent);
void ai_chat_page_exit(void);
void ai_chat_page_set_back_cb(void (*cb)(void *user_ctx), void *user_ctx);
void ai_chat_page_show_status(const char *text);
void ai_chat_page_append_message(const char *role, const char *text);
void ai_chat_page_test_press(void);
void ai_chat_page_test_release(void);

#ifdef __cplusplus
}
#endif
