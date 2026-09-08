// -*- coding: utf-8 -*-
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  lv_obj_t *main;
  lv_obj_t *label_status;
  lv_obj_t *image_icon;
  lv_obj_t *label_icon;
  lv_obj_t *image_weather;
  lv_obj_t *label_week;
  lv_obj_t *label2_time;
  lv_obj_t *label2_temperature;
  lv_obj_t *label2_temperature_degree;
  lv_obj_t *image_icon_1;
  lv_obj_t *image_icon_2;
  lv_obj_t *image_icon_3;
  lv_obj_t *label_icon_1;
  lv_obj_t *label_icon_2;
  lv_obj_t *label_icon_3;
  lv_obj_t *image_icon_4;
  lv_obj_t *image_icon_5;
  lv_obj_t *image_icon_6;
  lv_obj_t *label_icon_4;
  lv_obj_t *label_icon_5;
  lv_obj_t *label_icon_6;
  lv_obj_t *panel1;
  lv_obj_t *obj0;
  lv_obj_t *label_status_1;
  lv_obj_t *image_weather_1;
  lv_obj_t *image_weather_2;
} objects_t;

extern objects_t objects;

void app_ui_init(void);
void app_ui_tick(void);
void app_ui_home_icon_apply_geometry(void);
void app_ui_home_labels_move_foreground(void);

#ifdef __cplusplus
}
#endif
