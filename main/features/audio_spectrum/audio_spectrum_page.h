// 🧭 源码使用 UTF-8 编码
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

void audio_spectrum_page_enter(lv_obj_t *parent);
void audio_spectrum_page_exit(void);
void audio_spectrum_page_set_back_cb(void (*cb)(void *user_ctx),
                                     void *user_ctx);

#ifdef __cplusplus
}
#endif
