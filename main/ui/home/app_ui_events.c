// -*- coding: utf-8 -*-
#include "app_ui_events.h"

#include <stdint.h>

#include "app_assets.h"
#include "app_page_registry.h"
#include "app_ui.h"
#include "home_icon_nav.h"
#include "home_weather.h"
#include "lvgl.h"
#include "provision_page.h"

static void app_ui_apply_font_tree(lv_obj_t *obj, const lv_font_t *font) {
  if (!obj || !font) {
    return;
  }
  if (lv_obj_check_type(obj, &lv_keyboard_class)) {
    lv_obj_set_style_text_font(obj, font, LV_PART_MAIN);
    return;
  }
  lv_obj_set_style_text_font(obj, font, LV_PART_MAIN);
  lv_obj_set_style_text_font(obj, font, LV_PART_ITEMS);
  lv_obj_set_style_text_font(obj, font, LV_PART_TEXTAREA_PLACEHOLDER);

  uint32_t child_count = lv_obj_get_child_count(obj);
  for (uint32_t i = 0; i < child_count; i++) {
    app_ui_apply_font_tree(lv_obj_get_child(obj, i), font);
  }
}

void app_ui_events_init(void) {
  if (objects.main) {
    app_ui_apply_font_tree(objects.main, app_assets_font_ui_25());
    home_weather_restore_status_fonts();
  }
  if (objects.label_status) {
    lv_obj_add_flag(objects.label_status, LV_OBJ_FLAG_HIDDEN);
  }

  provision_page_init_ui();
  home_icon_nav_init(provision_page_is_visible);

  app_page_registry_init();
  home_weather_clock_init();

  if (provision_page_start_wifi() != ESP_OK) {
    return;
  }
}

void app_ui_events_set_home_active(bool active) {
  home_icon_nav_set_active(active);
  home_weather_set_active(active);
}
