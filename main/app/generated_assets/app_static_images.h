// -*- coding: utf-8 -*-
#pragma once

#include <stddef.h>
#include "app_assets.h"

#ifdef __cplusplus
extern "C" {
#endif

const lv_image_dsc_t *app_static_images_get(app_image_id_t id);
size_t app_static_images_count(void);

#ifdef __cplusplus
}
#endif
