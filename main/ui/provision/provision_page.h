// -*- coding: utf-8 -*-
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

void provision_page_init_ui(void);
esp_err_t provision_page_start_wifi(void);
void provision_page_enter(void *ctx);
void provision_page_exit(void *ctx);
bool provision_page_is_visible(void);

#ifdef __cplusplus
}
#endif
