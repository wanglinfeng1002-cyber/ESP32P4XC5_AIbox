// -*- coding: utf-8 -*-
#include "desktop_home.h"
#include "desktop_theme.h"
#include "studio_style.h"
#include "flip_clock_weather_icons.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_assets.h"
#include "app_page_catalog.h"
#include "app_task_manager.h"
#include "esp_log.h"

LV_FONT_DECLARE(desktop_digits_72);

static const char *TAG = "desktop_home";

enum { SCREEN_WIDTH = 1280, SCREEN_HEIGHT = 452, APP_HIT_TOP = 205, APP_HIT_BOTTOM = 440 };

static lv_obj_t *s_root;
static lv_obj_t *s_wallpaper;
static lv_obj_t *s_time_label;
static lv_obj_t *s_date_label;
static lv_obj_t *s_notice_label;
static lv_obj_t *s_weather_label;
static lv_obj_t *s_weather_detail;
static lv_obj_t *s_weather_icon;
static lv_obj_t *s_app_hit[DESKTOP_APP_COUNT];
static lv_obj_t *s_app_label[DESKTOP_APP_COUNT];
static lv_obj_t *s_dial;
static int s_dial_minute = -1;
static bool s_visible;
static lv_point_t s_press_point;
static bool s_dragged;

static void app_touch(lv_event_t *e) {
  lv_event_code_t code = lv_event_get_code(e);
  lv_indev_t *pointer = lv_indev_active();
  if (!pointer) return;
  lv_point_t pos;
  lv_indev_get_point(pointer, &pos);
  if (code == LV_EVENT_PRESSED) {
    s_press_point = pos;
    s_dragged = false;
    return;
  }
  if (abs(pos.x - s_press_point.x) > 26 || abs(pos.y - s_press_point.y) > 26) s_dragged = true;
  if (code == LV_EVENT_CLICKED && !s_dragged) {
    const app_page_descriptor_t *app = lv_event_get_user_data(e);
    ESP_LOGI(TAG, "桌面打开应用 %s", app->title);
    app_task_manager_request_switch(app->page);
  }
}

static void apply_style(void) {
  const desktop_theme_t *theme = desktop_theme_get();
  lv_image_set_src(s_wallpaper, &theme->wallpaper);
  lv_color_t ink = lv_color_hex(theme->ink);
  lv_obj_set_style_text_color(s_time_label, ink, 0);
  lv_obj_set_style_text_color(s_date_label, ink, 0);
  lv_obj_set_style_text_color(s_notice_label, ink, 0);
  lv_obj_set_style_text_color(s_weather_label, ink, 0);
  lv_obj_set_style_text_color(s_weather_detail, ink, 0);

  // 相邻物件以两者中心的中点划分热区，文字与物件共享同一次点击。
  for (int i = 0; i < DESKTOP_APP_COUNT; ++i) {
    int cx = theme->centers[i];
    int left = i == 0 ? 0 : (theme->centers[i - 1] + cx) / 2;
    int right = i + 1 == DESKTOP_APP_COUNT ? SCREEN_WIDTH : (cx + theme->centers[i + 1]) / 2;
    lv_obj_set_pos(s_app_hit[i], left, APP_HIT_TOP);
    lv_obj_set_size(s_app_hit[i], right - left, APP_HIT_BOTTOM - APP_HIT_TOP);
    lv_obj_set_pos(s_app_label[i], cx - left - 68, theme->caption_y - APP_HIT_TOP);
    lv_obj_set_style_text_color(s_app_label[i], lv_color_hex(theme->caption_ink), 0);
  }
}

static void draw_hand(lv_layer_t *layer, int x, int y, int angle, int length,
                      int width, uint32_t color) {
  lv_draw_line_dsc_t line;
  lv_draw_line_dsc_init(&line);
  line.color = lv_color_hex(color);
  line.width = width;
  line.round_start = line.round_end = 1;
  line.p1.x = x;
  line.p1.y = y;
  line.p2.x = x + lv_trigo_sin(angle) * length / 32768;
  line.p2.y = y - lv_trigo_sin(angle + 90) * length / 32768;
  lv_draw_line(layer, &line);
}

static void draw_dial(lv_event_t *event) {
  if (s_dial_minute < 0) return;
  lv_area_t area;
  lv_obj_get_coords(s_dial, &area);
  lv_layer_t *layer = lv_event_get_layer(event);
  int x = (area.x1 + area.x2) / 2;
  int y = (area.y1 + area.y2) / 2;
  int minute = s_dial_minute % 60;
  int hour_angle = (s_dial_minute / 60 % 12) * 30 + minute / 2;
  draw_hand(layer, x, y, minute * 6, 45, 3, 0x492C19);
  draw_hand(layer, x, y, hour_angle, 32, 4, 0x56331D);
  draw_hand(layer, x, y, hour_angle, 31, 2, 0x825331);
  lv_draw_rect_dsc_t hub;
  lv_draw_rect_dsc_init(&hub);
  hub.radius = LV_RADIUS_CIRCLE;
  hub.bg_color = lv_color_hex(0xB88C57);
  hub.border_color = lv_color_hex(0x6D472A);
  hub.border_width = 2;
  lv_area_t pivot = {x - 4, y - 4, x + 4, y + 4};
  lv_draw_rect(layer, &hub, &pivot);
}

static lv_obj_t *surface(lv_obj_t *parent, int x, int y, int w, int h) {
  lv_obj_t *obj = lv_obj_create(parent);
  lv_obj_remove_style_all(obj);
  lv_obj_set_pos(obj, x, y);
  lv_obj_set_size(obj, w, h);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  return obj;
}

esp_err_t desktop_home_create(lv_obj_t *parent) {
  if (!parent) return ESP_ERR_INVALID_ARG;
  if (s_root) return ESP_OK;

  if (app_page_catalog_home_nav_count() != DESKTOP_APP_COUNT) return ESP_ERR_INVALID_ARG;
  s_root = surface(parent, 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);
  s_wallpaper = lv_image_create(s_root);
  lv_obj_remove_flag(s_wallpaper, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

  // 与暖木整景原画的表轴 (528,289) 对齐。
  s_dial = surface(s_root, 478, 239, 101, 101);
  lv_obj_add_event_cb(s_dial, draw_dial, LV_EVENT_DRAW_MAIN, NULL);

  s_time_label = lv_label_create(s_root);
  lv_obj_set_pos(s_time_label, 52, 37);
  lv_obj_set_style_text_font(s_time_label, &desktop_digits_72, 0);
  lv_label_set_text(s_time_label, "--:--");

  s_date_label = lv_label_create(s_root);
  lv_obj_set_pos(s_date_label, 56, 117);
  lv_obj_set_style_text_font(s_date_label, app_assets_font_ui_25(), 0);
  lv_label_set_text(s_date_label, "等待校时");

  s_notice_label = lv_label_create(s_root);
  lv_obj_set_width(s_notice_label, 480);
  lv_obj_align(s_notice_label, LV_ALIGN_TOP_MID, 0, 34);
  lv_obj_set_style_text_font(s_notice_label, app_assets_font_ui_25(), 0);
  lv_obj_set_style_text_align(s_notice_label, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_long_mode(s_notice_label, LV_LABEL_LONG_DOT);
  lv_label_set_text(s_notice_label, "");
  lv_obj_add_flag(s_notice_label, LV_OBJ_FLAG_HIDDEN);

  s_weather_icon = lv_image_create(s_root);
  lv_obj_align(s_weather_icon, LV_ALIGN_TOP_RIGHT, -42, 23);
  lv_obj_add_flag(s_weather_icon, LV_OBJ_FLAG_HIDDEN);
  s_weather_label = lv_label_create(s_root);
  lv_obj_set_width(s_weather_label, 275);
  lv_obj_set_style_text_font(s_weather_label, app_assets_font_ui_25(), 0);
  lv_obj_set_style_text_align(s_weather_label, LV_TEXT_ALIGN_RIGHT, 0);
  lv_label_set_long_mode(s_weather_label, LV_LABEL_LONG_DOT);
  s_weather_detail = lv_label_create(s_root);
  lv_obj_set_width(s_weather_detail, 335);
  lv_obj_align(s_weather_detail, LV_ALIGN_TOP_RIGHT, -45, 79);
  lv_obj_set_style_text_font(s_weather_detail, app_assets_font_ui_25(), 0);
  lv_obj_set_style_text_align(s_weather_detail, LV_TEXT_ALIGN_RIGHT, 0);
  lv_obj_set_style_text_opa(s_weather_detail, LV_OPA_80, 0);
  lv_label_set_long_mode(s_weather_detail, LV_LABEL_LONG_DOT);
  desktop_home_set_weather(NULL, false);

  for (int i = 0; i < DESKTOP_APP_COUNT; ++i) {
    const app_page_descriptor_t *app = app_page_catalog_home_nav_get(i);
    lv_obj_t *hit = surface(s_root, 0, 0, 1, 1);
    lv_obj_add_flag(hit, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(hit, app_touch, LV_EVENT_PRESSED, (void *)app);
    lv_obj_add_event_cb(hit, app_touch, LV_EVENT_PRESSING, (void *)app);
    lv_obj_add_event_cb(hit, app_touch, LV_EVENT_CLICKED, (void *)app);
    lv_obj_t *label = lv_label_create(hit);
    lv_label_set_text(label, app->title);
    lv_obj_set_style_bg_color(label, lv_color_hex(STUDIO_LINEN), 0);
    lv_obj_set_style_bg_opa(label, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(label, 7, 0);
    lv_obj_set_style_border_color(label, lv_color_hex(STUDIO_RIM), 0);
    lv_obj_set_style_border_width(label, 1, 0);
    lv_obj_set_style_pad_ver(label, 2, 0);
    lv_obj_set_width(label, 136);
    lv_obj_set_style_text_font(label, app_assets_font_ui_25(), 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
    s_app_hit[i] = hit;
    s_app_label[i] = label;
  }

  s_visible = true;
  apply_style();
  ESP_LOGI(TAG, "✅ 多应用桌面启动器已创建 (%u 个应用)", (unsigned)DESKTOP_APP_COUNT);
  return ESP_OK;
}

void desktop_home_set_visible(bool visible) {
  if (!s_root) return;
  s_visible = visible;
  if (visible) {
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_root);
  } else {
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
  }
}

bool desktop_home_is_visible(void) { return s_root != NULL && s_visible; }

void desktop_home_set_clock(const char *hhmm, const struct tm *local_time) {
  if (!s_root) return;
  static const char *const weekday[] = {
      "星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"};
  char date_week[48] = "等待校时";
  int minute_of_day = -1;
  if (local_time) {
    const char *wday =
        (local_time->tm_wday >= 0 && local_time->tm_wday < 7)
            ? weekday[local_time->tm_wday]
            : "";
    snprintf(date_week, sizeof(date_week), "%04d年%02d月%02d日  %s",
             local_time->tm_year + 1900, local_time->tm_mon + 1, local_time->tm_mday,
             wday);
    minute_of_day = local_time->tm_hour * 60 + local_time->tm_min;
  }
  if (minute_of_day != s_dial_minute) {
    s_dial_minute = minute_of_day;
    lv_obj_invalidate(s_dial);
  }
  if (s_time_label && hhmm && strcmp(lv_label_get_text(s_time_label), hhmm) != 0) {
    lv_label_set_text(s_time_label, hhmm);
  }
  if (s_date_label && strcmp(lv_label_get_text(s_date_label), date_week) != 0) {
    lv_label_set_text(s_date_label, date_week);
  }
}

static const lv_image_dsc_t *weather_icon(const char *condition) {
  if (strstr(condition, "雷")) return &flip_weather_img_thunderstorm;
  if (strstr(condition, "雪")) return &flip_weather_img_snow;
  if (strstr(condition, "雨")) return &flip_weather_img_rain;
  if (strstr(condition, "多云")) return &flip_weather_img_partly_cloudy;
  if (strstr(condition, "阴") || strstr(condition, "云")) return &flip_weather_img_cloudy;
  if (strstr(condition, "晴")) return &flip_weather_img_sunny;
  return NULL;
}

void desktop_home_set_weather(const home_weather_t *weather, bool stale) {
  if (!s_weather_label) return;
  const lv_image_dsc_t *icon = weather ? weather_icon(weather->condition) : NULL;
  if (icon) {
    lv_image_set_src(s_weather_icon, icon);
    lv_obj_remove_flag(s_weather_icon, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_add_flag(s_weather_icon, LV_OBJ_FLAG_HIDDEN);
  }
  lv_obj_align(s_weather_label, LV_ALIGN_TOP_RIGHT, icon ? -103 : -45, 34);
  if (!weather) {
    lv_label_set_text(s_weather_label, stale ? "天气暂不可用" : "天气待更新");
    lv_label_set_text(s_weather_detail, "");
    return;
  }
  lv_label_set_text_fmt(s_weather_label, "%s  %d℃", weather->condition, weather->temperature);
  lv_label_set_text_fmt(s_weather_detail, "%s%s  %s", stale ? "上次 · " : "",
                        weather->city, weather->report_time);
}

void desktop_home_set_notice(const char *title, const char *detail) {
  if (!s_notice_label) return;
  const char *text = (title && *title) ? title : ((detail && *detail) ? detail : "");
  if (text[0] == '\0') {
    lv_obj_add_flag(s_notice_label, LV_OBJ_FLAG_HIDDEN);
    return;
  }
  if (strcmp(lv_label_get_text(s_notice_label), text) != 0) {
    lv_label_set_text(s_notice_label, text);
  }
  lv_obj_remove_flag(s_notice_label, LV_OBJ_FLAG_HIDDEN);
}
