// -*- coding: utf-8 -*-
#include "home_weather.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "app_assets.h"
#include "app_page_runtime.h"
#include "app_ui.h"
#include "esp_log.h"
#include "lvgl.h"
#include "sntp_helper.h"
#include "weather_service.h"
#include "wifi_scanner.h"

static const char *TAG = "home_weather";

static weather_info_t s_weather_snapshot;
static calendar_info_t s_calendar_snapshot;
static bool s_services_started = false;
static bool s_home_active = true;
static lv_timer_t *s_clock_timer = NULL;
static int s_last_min = -1;
static int s_last_yday = -1;
static int s_last_wifi_bars = -1;
static bool s_last_wifi_connected = false;
static uint8_t s_wifi_tick_divider = 0;

static const lv_image_dsc_t *map_weather_icon(const char *weather) {
  if (!weather || !*weather) return app_assets_get_image(APP_IMAGE_PARTLY_CLOUDY);
  if (strstr(weather, "雷")) return app_assets_get_image(APP_IMAGE_THUNDERSTORM);
  if (strstr(weather, "雪")) return app_assets_get_image(APP_IMAGE_SNOW);
  if (strstr(weather, "雨")) return app_assets_get_image(APP_IMAGE_RAIN);
  if (strstr(weather, "晴")) return app_assets_get_image(APP_IMAGE_SUNNY);
  if (strstr(weather, "多云")) return app_assets_get_image(APP_IMAGE_PARTLY_CLOUDY);
  if (strstr(weather, "阴") || strstr(weather, "云") || strstr(weather, "雾") ||
      strstr(weather, "霾")) {
    return app_assets_get_image(APP_IMAGE_CLOUDY);
  }
  return app_assets_get_image(APP_IMAGE_PARTLY_CLOUDY);
}

static int rssi_to_wifi_bars(int8_t rssi) {
  if (rssi >= -55) return 4;
  if (rssi >= -65) return 3;
  if (rssi >= -75) return 2;
  return 1;
}

static const lv_image_dsc_t *map_wifi_icon(int bars) {
  switch (bars) {
    case 4:
      return app_assets_get_image(APP_IMAGE_WIFI_4);
    case 3:
      return app_assets_get_image(APP_IMAGE_WIFI_3);
    case 2:
      return app_assets_get_image(APP_IMAGE_WIFI_2);
    default:
      return app_assets_get_image(APP_IMAGE_WIFI_1);
  }
}

static void set_wifi_icon_src(lv_obj_t *obj, const lv_image_dsc_t *src,
                              bool connected) {
  if (!obj) return;
  lv_image_set_src(obj, src);
  lv_obj_set_style_image_opa(obj, connected ? 255 : 90, LV_PART_MAIN);
}

static void apply_wifi_status_to_ui(void) {
  bool connected = wifi_scanner_is_connected();
  int bars = 1;
  int8_t rssi = -127;
  if (connected && wifi_scanner_get_rssi(&rssi) == ESP_OK) {
    bars = rssi_to_wifi_bars(rssi);
  }

  const lv_image_dsc_t *icon = map_wifi_icon(bars);
  set_wifi_icon_src(objects.image_weather_1, icon, connected);
  set_wifi_icon_src(objects.image_weather_2, icon, connected);

  if (s_last_wifi_connected != connected || s_last_wifi_bars != bars) {
    if (connected) {
      ESP_LOGI(TAG, "📶 主页 Wi-Fi 信号更新: rssi=%d bars=%d", rssi, bars);
    } else {
      ESP_LOGW(TAG, "⚠️ 主页 Wi-Fi 已断开，图标切到弱信号状态");
    }
    s_last_wifi_connected = connected;
    s_last_wifi_bars = bars;
  }
}

static const char *weekday_from_tm(int tm_wday) {
  static const char *weekdays[] = {"星期日", "星期一", "星期二", "星期三",
                                   "星期四", "星期五", "星期六"};
  if (tm_wday < 0 || tm_wday >= (int)(sizeof(weekdays) / sizeof(weekdays[0]))) {
    return "星期-";
  }
  return weekdays[tm_wday];
}

// ⚡ 只在值真的变了时才写样式。
//    本函数被每秒一次的 clock_tick_cb 无条件调用，而 lv_obj_set_style_* 不比较
//    新旧值：即使字体没变也会 refresh_style + 标脏布局，级联下来主页待机时每秒
//    要重绘约 25% 屏幕（实测 4.3~5.9ms / 149246 px / 18 块）。字体在
//    app_assets_init() 之后不会再变，所以这里加一层比较，既保留"被改掉就恢复"
//    的兜底语义，又让常态下零代价。
static void set_text_font_if_changed(lv_obj_t *obj, const lv_font_t *font) {
  if (!obj || !font) {
    return;
  }
  if (lv_obj_get_style_text_font(obj, LV_PART_MAIN) == font) {
    return;
  }
  lv_obj_set_style_text_font(obj, font, LV_PART_MAIN);
}

void home_weather_restore_status_fonts(void) {
  set_text_font_if_changed(objects.label2_time, app_assets_font_title_40());
  set_text_font_if_changed(objects.label2_temperature, app_assets_font_ui_25());
  set_text_font_if_changed(objects.label_week, app_assets_font_ui_25());
  if (objects.label_week &&
      lv_obj_get_style_text_letter_space(objects.label_week, LV_PART_MAIN) != 0) {
    lv_obj_set_style_text_letter_space(objects.label_week, 0, LV_PART_MAIN);
  }
}

static void normalize_temperature(const char *src, char *dst, size_t dst_size) {
  if (!src || !dst || dst_size < 2) return;
  size_t n = 0;
  bool seen_digit = false;
  for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
    if (*p == '-' && !seen_digit) {
      if (n < dst_size - 1) dst[n++] = '-';
    } else if (*p >= '0' && *p <= '9') {
      if (n < dst_size - 1) dst[n++] = *p;
      seen_digit = true;
    } else if (seen_digit) {
      break;
    }
  }
  if (n == 0 && n < dst_size - 1) {
    dst[n++] = '-';
  }
  dst[n] = '\0';
}

static void apply_weather_snapshot_to_ui(void) {
  if (objects.image_weather) {
    lv_image_set_src(objects.image_weather,
                     map_weather_icon(s_weather_snapshot.weather));
  }
  if (objects.label2_temperature && s_weather_snapshot.temperature[0]) {
    char buf[16];
    normalize_temperature(s_weather_snapshot.temperature, buf, sizeof(buf));
    home_weather_restore_status_fonts();
    lv_label_set_text(objects.label2_temperature, buf);
  }
}

static void weather_apply_async(void *unused) {
  LV_UNUSED(unused);
  if (!s_home_active) return;
  if (!app_page_runtime_lvgl_lock(0)) return;
  apply_weather_snapshot_to_ui();
  app_page_runtime_lvgl_unlock();
}

static void calendar_apply_async(void *unused) {
  LV_UNUSED(unused);
  ESP_LOGI(TAG, "📅 农历快照: %s %s | 宜=%s | 忌=%s",
           s_calendar_snapshot.chinese_year, s_calendar_snapshot.lunar_str,
           s_calendar_snapshot.suitable, s_calendar_snapshot.taboo);
}

static void on_weather_received(const weather_info_t *info) {
  if (!info) return;
  s_weather_snapshot = *info;
  app_page_runtime_lvgl_async_call(weather_apply_async, NULL);
}

static void on_calendar_received(const calendar_info_t *info) {
  if (!info) return;
  s_calendar_snapshot = *info;
  app_page_runtime_lvgl_async_call(calendar_apply_async, NULL);
}

static void update_home_clock(bool force) {
  if (!s_home_active) return;
  bool synced = sntp_helper_is_synced();
  if (!synced && !force) return;

  if (!synced) {
    if (objects.label2_time) {
      lv_label_set_text(objects.label2_time, "--:--");
    }
    if (objects.label_week) {
      lv_label_set_text(objects.label_week, "等待校时");
    }
    return;
  }

  home_weather_restore_status_fonts();

  time_t now;
  time(&now);
  struct tm tm_now;
  localtime_r(&now, &tm_now);

  static char timebuf[16];
  if (force || tm_now.tm_min != s_last_min) {
    s_last_min = tm_now.tm_min;
    snprintf(timebuf, sizeof(timebuf), "%02d:%02d", tm_now.tm_hour,
             tm_now.tm_min);
    if (objects.label2_time) {
      lv_label_set_text(objects.label2_time, timebuf);
    }
  }

  if (force || tm_now.tm_yday != s_last_yday) {
    s_last_yday = tm_now.tm_yday;
    static char datebuf[48];
    snprintf(datebuf, sizeof(datebuf), "%02d月%02d日  %s", tm_now.tm_mon + 1,
             tm_now.tm_mday, weekday_from_tm(tm_now.tm_wday));
    if (objects.label_week) {
      lv_label_set_text(objects.label_week, datebuf);
    }
  }
}

static void clock_tick_cb(lv_timer_t *timer) {
  LV_UNUSED(timer);
  update_home_clock(false);
  if (++s_wifi_tick_divider >= 5) {
    s_wifi_tick_divider = 0;
    apply_wifi_status_to_ui();
  }
}

static void ensure_clock_timer(void) {
  if (!s_clock_timer) {
    s_clock_timer =
        app_page_runtime_timer_create(APP_PAGE_HOME, clock_tick_cb, 1000, NULL);
  }
}

static void clock_sync_apply_async(void *unused) {
  LV_UNUSED(unused);
  if (!app_page_runtime_lvgl_lock(0)) return;
  update_home_clock(true);
  app_page_runtime_lvgl_unlock();
}

static void on_time_synced(void *user_ctx) {
  LV_UNUSED(user_ctx);
  s_last_min = -1;
  s_last_yday = -1;
  app_page_runtime_lvgl_async_call(clock_sync_apply_async, NULL);
}

void home_weather_clock_refresh_now(void) {
  if (!app_page_runtime_lvgl_lock(0)) return;
  update_home_clock(true);
  app_page_runtime_lvgl_unlock();
}

void home_weather_time_service_start_once(void) {
  sntp_helper_set_sync_cb(on_time_synced, NULL);
  esp_err_t err = sntp_helper_init();
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "⚠️ sntp_helper_init: %s", esp_err_to_name(err));
  }
}

void home_weather_clock_init(void) {
  s_home_active = true;
  ensure_clock_timer();
  update_home_clock(true);
  apply_wifi_status_to_ui();
}

void home_weather_set_active(bool active) {
  if (s_home_active == active) {
    return;
  }
  s_home_active = active;

  if (s_clock_timer) {
    if (active) {
      lv_timer_resume(s_clock_timer);
    } else {
      app_page_runtime_timer_delete(&s_clock_timer);
    }
  }

  ESP_LOGI(TAG, "%s主页天气/时钟刷新", active ? "▶️ 恢复" : "⏸️ 暂停");
  if (active) {
    ensure_clock_timer();
    s_last_min = -1;
    s_last_yday = -1;
    home_weather_restore_status_fonts();
    update_home_clock(true);
    apply_wifi_status_to_ui();
    apply_weather_snapshot_to_ui();
  }
}

void home_weather_start_services_once(void) {
  if (s_services_started) return;
  s_services_started = true;
  ESP_LOGI(TAG, "🌐 Wi-Fi 已连, 启动 weather_service");
  home_weather_time_service_start_once();
  weather_service_init(on_weather_received, on_calendar_received);
  weather_service_start();
}
