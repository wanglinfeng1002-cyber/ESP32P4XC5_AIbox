// -*- coding: utf-8 -*-
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "app_assets.h"
#include "app_task_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  app_page_t page;
  const char *name;
  const char *title;
  const char *home_label;
  app_image_id_t home_icon;
  bool show_on_home;
} app_page_descriptor_t;

const app_page_descriptor_t *app_page_catalog_get(app_page_t page);
const char *app_page_catalog_name(app_page_t page);
const char *app_page_catalog_title(app_page_t page);
size_t app_page_catalog_home_nav_count(void);
const app_page_descriptor_t *app_page_catalog_home_nav_get(size_t index);

#ifdef __cplusplus
}
#endif
