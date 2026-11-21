#pragma once

#include "app_assets.h"

enum { DESKTOP_APP_COUNT = 6 };

typedef struct {
    uint32_t ink;
    uint32_t caption_ink;
    int16_t centers[DESKTOP_APP_COUNT];
    int16_t caption_y;
    lv_image_dsc_t wallpaper;
} desktop_theme_t;

const desktop_theme_t *desktop_theme_get(void);
const lv_image_dsc_t *desktop_default_icon(app_image_id_t id);
