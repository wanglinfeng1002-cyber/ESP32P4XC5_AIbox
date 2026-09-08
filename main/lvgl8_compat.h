// -*- coding: utf-8 -*-
// 🔁 LVGL8 迁移兼容层：把项目中残留的 LVGL9 命名收敛到 LVGL8 API
#pragma once

#include "lvgl.h"

#if LVGL_VERSION_MAJOR == 8

#include "esp_lvgl_port_compatibility.h"

typedef lv_img_dsc_t lv_image_dsc_t;
typedef lv_img_cf_t lv_color_format_t;

#ifndef LV_COLOR_FORMAT_ARGB8888
#define LV_COLOR_FORMAT_ARGB8888 LV_IMG_CF_RGBA8888
#endif

#ifndef LV_COLOR_FORMAT_RGB888
#define LV_COLOR_FORMAT_RGB888 LV_IMG_CF_RGB888
#endif

#ifndef LV_IMAGE_HEADER_MAGIC
#define LV_IMAGE_HEADER_MAGIC 0
#endif

#define lv_screen_active lv_scr_act
#define lv_screen_load lv_scr_load
#define lv_display_get_default lv_disp_get_default
#define lv_display_set_theme lv_disp_set_theme
#define lv_display_set_rotation lv_disp_set_rotation

#define lv_image_create lv_img_create
#define lv_image_set_src lv_img_set_src
#define lv_image_set_antialias lv_img_set_antialias
#define lv_image_set_scale lv_img_set_zoom
#define LV_SCALE_NONE LV_IMG_ZOOM_NONE
#define lv_image_set_inner_align(obj, align) ((void)(obj), (void)(align))
#define LV_IMAGE_ALIGN_CENTER LV_ALIGN_CENTER

#define lv_button_create lv_btn_create
#define lv_obj_delete lv_obj_del
#define lv_obj_remove_flag lv_obj_clear_flag
#define lv_obj_remove_state lv_obj_clear_state
#define lv_obj_get_child_count lv_obj_get_child_cnt
#define lv_event_get_target_obj lv_event_get_target

// 🧩 LVGL8 的 LONG_DOT 会改写 label 文本，静态字符串在 flash 中会触发 Store fault
#define lv_label_set_text_static lv_label_set_text

#define lv_obj_set_style_bg_image_src lv_obj_set_style_bg_img_src
#define lv_obj_set_style_image_opa lv_obj_set_style_img_opa
#define lv_obj_set_style_shadow_offset_y lv_obj_set_style_shadow_ofs_y
#define lv_obj_set_style_transform_scale_x lv_obj_set_style_transform_zoom
#define lv_obj_set_style_transform_scale_y lv_obj_set_style_transform_zoom
#define LV_STYLE_TRANSFORM_SCALE_Y LV_STYLE_TRANSFORM_ZOOM

#define lv_indev_active lv_indev_get_act

#define lv_timer_delete lv_timer_del
#define lv_timer_get_user_data(timer) ((timer)->user_data)

#define lv_anim_delete lv_anim_del
#define lv_anim_set_duration lv_anim_set_time
#define lv_anim_set_completed_cb lv_anim_set_ready_cb
#define lv_anim_set_playback_duration lv_anim_set_playback_time

#endif
