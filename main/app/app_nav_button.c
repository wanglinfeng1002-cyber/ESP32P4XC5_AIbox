// -*- coding: utf-8 -*-
#include "app_nav_button.h"

#include "app_assets.h"
#include "studio_style.h"

lv_obj_t *app_nav_button_create_home(lv_obj_t *parent, lv_align_t align,
                                     int32_t x_ofs, int32_t y_ofs,
                                     lv_event_cb_t cb, void *user_data) {
  if (!parent) {
    return NULL;
  }

  lv_obj_t *btn = lv_button_create(parent);
  lv_obj_set_size(btn, 112, 38);
  if (align != LV_ALIGN_DEFAULT) {
    lv_obj_align(btn, align, x_ofs, y_ofs);
  }
  lv_obj_set_style_radius(btn, 8, 0);
  lv_obj_set_style_bg_color(btn, lv_color_hex(STUDIO_WALNUT), 0);
  lv_obj_set_style_bg_color(btn, lv_color_hex(STUDIO_INK), LV_STATE_PRESSED);
  lv_obj_set_style_border_width(btn, 0, 0);
  lv_obj_set_style_shadow_width(btn, 0, 0);
  lv_obj_set_style_pad_all(btn, 0, 0);
  lv_obj_set_ext_click_area(btn, 8);
  studio_add_wood_key(btn, STUDIO_KEY_WALNUT);
  if (cb) {
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
  }

  lv_obj_t *label = lv_label_create(btn);
  lv_label_set_text(label, "返回桌面");
  lv_obj_set_style_text_color(label, lv_color_hex(STUDIO_PAPER), 0);
  lv_obj_set_style_text_font(label, app_assets_font_ui_25(), 0);
  lv_obj_set_width(label, 108);
  lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_pad_all(label, 0, 0);
  lv_obj_center(label);
  return btn;
}
