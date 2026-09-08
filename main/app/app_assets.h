// -*- coding: utf-8 -*-
#pragma once

#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  APP_IMAGE_BLACKGRAND = 0,
  APP_IMAGE_CHART,
  APP_IMAGE_CLOUDY,
  APP_IMAGE_DEVICE,
  APP_IMAGE_GAME,
  APP_IMAGE_GAME_2048,
  APP_IMAGE_MESSAGE,
  APP_IMAGE_MUSIC,
  APP_IMAGE_PARTLY_CLOUDY,
  APP_IMAGE_RAIN,
  APP_IMAGE_SETTINGS,
  APP_IMAGE_SNOW,
  APP_IMAGE_SUNNY,
  APP_IMAGE_THUNDERSTORM,
  APP_IMAGE_WEATHER,
  APP_IMAGE_WIFI_1,
  APP_IMAGE_WIFI_2,
  APP_IMAGE_WIFI_3,
  APP_IMAGE_WIFI_4,
  APP_IMAGE_GAME_DINO,
  APP_IMAGE_GAME_BREAKOUT,
  APP_IMAGE_COUNT,
} app_image_id_t;

esp_err_t app_assets_init(void);
void app_assets_warmup_game_fonts(void);

const lv_font_t *app_assets_font_ui_25(void);
const lv_font_t *app_assets_font_title_40(void);
const lv_font_t *app_assets_font_number_24(void);
const lv_font_t *app_assets_font_number_40(void);
const lv_font_t *app_assets_font_clock_320(void);
const lv_font_t *app_assets_font_body_25(void);

/* 🔁 兼容旧接口：后续新增代码优先使用上面的语义化字体接口 */
const lv_font_t *app_assets_get_font_20(void);
const lv_font_t *app_assets_get_font_40(void);
const lv_font_t *app_assets_get_number_24(void);
const lv_font_t *app_assets_get_number_40(void);
const lv_font_t *app_assets_get_bebas_320(void);
const lv_font_t *app_assets_get_alimama_20(void);

const lv_image_dsc_t *app_assets_get_image(app_image_id_t id);

#ifdef __cplusplus
}
#endif
