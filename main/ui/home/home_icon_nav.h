// -*- coding: utf-8 -*-
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*home_icon_nav_blocked_cb_t)(void);

void home_icon_nav_init(home_icon_nav_blocked_cb_t blocked_cb);
void home_icon_nav_refresh(void);
void home_icon_nav_set_active(bool active);

#ifdef __cplusplus
}
#endif
