// -*- coding: utf-8 -*-
#include "app_ui.h"

#include <string.h>

#include "app_assets.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

objects_t objects;

static const char *TAG = "app_ui";

#define HOME_FONT25_LABEL_H 32

static const lv_font_t *font20(void) { return app_assets_font_ui_25(); }
static const lv_font_t *font40(void) { return app_assets_font_title_40(); }

typedef struct {
  lv_obj_t **image;
  int32_t x;
  int32_t y;
  int32_t scale_x;
  int32_t scale_y;
} home_icon_geometry_t;

static home_icon_geometry_t s_home_icon_geometries[] = {
    {.image = &objects.image_icon_1, .x = 770, .y = 104, .scale_x = 200, .scale_y = 220},
    {.image = &objects.image_icon_2, .x = 977, .y = 153, .scale_x = 160, .scale_y = 180},
    {.image = &objects.image_icon_3, .x = 1143, .y = 192, .scale_x = 130, .scale_y = 160},
    {.image = &objects.image_icon_4, .x = 310, .y = 106, .scale_x = 200, .scale_y = 220},
    {.image = &objects.image_icon_5, .x = 131, .y = 139, .scale_x = 180, .scale_y = 200},
    {.image = &objects.image_icon_6, .x = 3, .y = 196, .scale_x = 130, .scale_y = 160},
};

#if LVGL_VERSION_MAJOR == 8
#define HOME_ICON_SCALE_CACHE_MAX 42

typedef struct {
  bool used;
  const lv_image_dsc_t *source;
  int32_t scale_x;
  int32_t scale_y;
  lv_image_dsc_t scaled;
  uint8_t *scaled_data;
  uint32_t scaled_data_size;
} home_icon_scale_cache_t;

static home_icon_scale_cache_t s_home_icon_scale_cache[HOME_ICON_SCALE_CACHE_MAX];

static const app_image_id_t s_home_nav_icon_ids[] = {
    APP_IMAGE_DEVICE, APP_IMAGE_MUSIC, APP_IMAGE_MESSAGE, APP_IMAGE_WEATHER,
    APP_IMAGE_CHART,  APP_IMAGE_GAME,  APP_IMAGE_SETTINGS,
};
#endif

static void set_label_style(lv_obj_t *obj, lv_color_t color,
                            const lv_font_t *font, lv_text_align_t align) {
  lv_obj_set_style_text_color(obj, color, LV_PART_MAIN);
  lv_obj_set_style_text_opa(obj, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_text_font(obj, font, LV_PART_MAIN);
  lv_obj_set_style_base_dir(obj, LV_BASE_DIR_AUTO, LV_PART_MAIN);
  lv_obj_set_style_text_align(obj, align, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, LV_PART_MAIN);
}

static lv_obj_t *create_label(lv_obj_t *parent, int32_t x, int32_t y,
                              int32_t w, int32_t h, const char *text,
                              lv_color_t color, const lv_font_t *font,
                              lv_text_align_t align) {
  lv_obj_t *obj = lv_label_create(parent);
  lv_obj_set_pos(obj, x, y);
  lv_obj_set_size(obj, w, h);
  set_label_style(obj, color, font, align);
  lv_label_set_long_mode(obj, LV_LABEL_LONG_CLIP);
  lv_label_set_text(obj, text);
  return obj;
}

static void log_home_label_state(const char *name, lv_obj_t *label) {
  if (!label) {
    ESP_LOGW(TAG, "⚠️ 主页标签自检: %s 对象为空", name);
    return;
  }
  const lv_font_t *font = lv_obj_get_style_text_font(label, LV_PART_MAIN);
  const char *text = lv_label_get_text(label);
  ESP_LOGI(TAG,
           "🏷️ 主页标签自检: %s text=%s font=%p size=%ldx%ld pos=(%ld,%ld)",
           name, text ? text : "(null)", font, (long)lv_obj_get_width(label),
           (long)lv_obj_get_height(label), (long)lv_obj_get_x(label),
           (long)lv_obj_get_y(label));
}

static void log_home_font_state_once(void) {
  static bool logged = false;
  if (logged) {
    return;
  }
  logged = true;
  log_home_label_state("center", objects.label_icon);
  log_home_label_state("stock", objects.label_icon_1);
  log_home_label_state("game", objects.label_icon_2);
  log_home_label_state("settings", objects.label_icon_3);
  log_home_label_state("ai", objects.label_icon_4);
  log_home_label_state("music", objects.label_icon_5);
  log_home_label_state("device", objects.label_icon_6);
}

static lv_obj_t *create_image(lv_obj_t *parent, int32_t x, int32_t y,
                              app_image_id_t image_id) {
  const lv_image_dsc_t *src = app_assets_get_image(image_id);
  lv_obj_t *obj = lv_image_create(parent);
  lv_obj_set_pos(obj, x, y);
  lv_image_set_src(obj, src);
  if (src != NULL) {
    lv_obj_set_size(obj, src->header.w, src->header.h);
  } else {
    lv_obj_set_size(obj, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  }
  return obj;
}

#if LVGL_VERSION_MAJOR == 8
// LVGL8 没有 lv_image_set_scale，图标缩放要自己算目标尺寸；LVGL9 用不到
static int32_t scale_coord(int32_t value, int32_t scale) {
  return (value * scale + LV_SCALE_NONE / 2) / LV_SCALE_NONE;
}

static const lv_image_dsc_t *unwrap_cached_home_icon_source(
    const lv_image_dsc_t *src) {
  for (size_t i = 0; i < HOME_ICON_SCALE_CACHE_MAX; i++) {
    if (s_home_icon_scale_cache[i].used &&
        src == &s_home_icon_scale_cache[i].scaled) {
      return s_home_icon_scale_cache[i].source;
    }
  }
  return src;
}

static home_icon_scale_cache_t *find_home_icon_cache(
    const lv_image_dsc_t *src, int32_t scale_x, int32_t scale_y) {
  for (size_t i = 0; i < HOME_ICON_SCALE_CACHE_MAX; i++) {
    home_icon_scale_cache_t *entry = &s_home_icon_scale_cache[i];
    if (entry->used && entry->source == src && entry->scale_x == scale_x &&
        entry->scale_y == scale_y) {
      return entry;
    }
  }
  return NULL;
}

static home_icon_scale_cache_t *alloc_home_icon_cache_slot(void) {
  for (size_t i = 0; i < HOME_ICON_SCALE_CACHE_MAX; i++) {
    if (!s_home_icon_scale_cache[i].used) {
      return &s_home_icon_scale_cache[i];
    }
  }
  return NULL;
}

static const lv_image_dsc_t *get_scaled_home_icon(const lv_image_dsc_t *src,
                                                  int32_t scale_x,
                                                  int32_t scale_y) {
  src = unwrap_cached_home_icon_source(src);
  if (!src || !src->data || src->header.w == 0 || src->header.h == 0) {
    return src;
  }

  home_icon_scale_cache_t *entry =
      find_home_icon_cache(src, scale_x, scale_y);
  if (entry) {
    return &entry->scaled;
  }

  entry = alloc_home_icon_cache_slot();
  if (!entry) {
    ESP_LOGW(TAG, "⚠️ 主页图标缩放缓存已满，回退原图绘制");
    return src;
  }

  const int32_t dst_w = scale_coord(src->header.w, scale_x);
  const int32_t dst_h = scale_coord(src->header.h, scale_y);
  const size_t pixel_size = LV_IMG_PX_SIZE_ALPHA_BYTE;
  const uint32_t required_size = (uint32_t)((size_t)dst_w * dst_h * pixel_size);

  entry->scaled_data =
      (uint8_t *)heap_caps_malloc(required_size,
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!entry->scaled_data) {
    entry->scaled_data =
        (uint8_t *)heap_caps_malloc(required_size, MALLOC_CAP_8BIT);
  }
  if (!entry->scaled_data) {
    ESP_LOGE(TAG, "❌ 主页图标缩放缓存分配失败: %u bytes",
             (unsigned)required_size);
    return src;
  }

  const uint8_t *src_data = (const uint8_t *)src->data;
  uint8_t *dst_data = entry->scaled_data;
  const int32_t src_w = src->header.w;
  const int32_t src_h = src->header.h;

  // 🎨 LVGL8 不支持 X/Y 非等比缩放，首次生成后缓存，滑动时直接复用。
  for (int32_t y = 0; y < dst_h; y++) {
    const int32_t src_y = (int32_t)(((int64_t)y * src_h) / dst_h);
    for (int32_t x = 0; x < dst_w; x++) {
      const int32_t src_x = (int32_t)(((int64_t)x * src_w) / dst_w);
      const uint8_t *src_px =
          src_data + ((size_t)src_y * src_w + src_x) * pixel_size;
      uint8_t *dst_px = dst_data + ((size_t)y * dst_w + x) * pixel_size;
      memcpy(dst_px, src_px, pixel_size);
    }
  }

  memset(&entry->scaled, 0, sizeof(entry->scaled));
  entry->scaled.header.cf = src->header.cf;
  entry->scaled.header.w = dst_w;
  entry->scaled.header.h = dst_h;
  entry->scaled.data_size = required_size;
  entry->scaled.data = entry->scaled_data;
  entry->scaled_data_size = required_size;
  entry->source = src;
  entry->scale_x = scale_x;
  entry->scale_y = scale_y;
  entry->used = true;
  return &entry->scaled;
}

static void prewarm_home_icon_scale_cache(void) {
  size_t before = 0;
  for (size_t i = 0; i < HOME_ICON_SCALE_CACHE_MAX; i++) {
    if (s_home_icon_scale_cache[i].used) before++;
  }

  for (size_t icon = 0;
       icon < sizeof(s_home_nav_icon_ids) / sizeof(s_home_nav_icon_ids[0]);
       icon++) {
    const lv_image_dsc_t *src = app_assets_get_image(s_home_nav_icon_ids[icon]);
    for (size_t slot = 0;
         slot < sizeof(s_home_icon_geometries) / sizeof(s_home_icon_geometries[0]);
         slot++) {
      (void)get_scaled_home_icon(src, s_home_icon_geometries[slot].scale_x,
                                 s_home_icon_geometries[slot].scale_y);
    }
  }

  size_t after = 0;
  uint32_t bytes = 0;
  for (size_t i = 0; i < HOME_ICON_SCALE_CACHE_MAX; i++) {
    if (s_home_icon_scale_cache[i].used) {
      after++;
      bytes += s_home_icon_scale_cache[i].scaled_data_size;
    }
  }
  ESP_LOGI(TAG, "⚡ 主页图标缩放缓存已预热: %u->%u 项, %u bytes",
           (unsigned)before, (unsigned)after, (unsigned)bytes);
}

static bool apply_scaled_home_icon(home_icon_geometry_t *geometry,
                                   const lv_image_dsc_t *src) {
  if (!geometry || !src) {
    return false;
  }
  const lv_image_dsc_t *scaled =
      get_scaled_home_icon(src, geometry->scale_x, geometry->scale_y);
  if (!scaled) return false;
  lv_image_set_src(*geometry->image, scaled);
  lv_obj_set_size(*geometry->image, scaled->header.w, scaled->header.h);
  return true;
}
#endif

static void set_home_icon_geometry(home_icon_geometry_t *geometry) {
  if (!geometry || !geometry->image) {
    return;
  }
  lv_obj_t *obj = *geometry->image;
  if (!obj) {
    return;
  }
#if LVGL_VERSION_MAJOR == 8
  const lv_image_dsc_t *src =
      unwrap_cached_home_icon_source((const lv_image_dsc_t *)lv_img_get_src(obj));
  if (!src) {
    lv_obj_set_pos(obj, geometry->x, geometry->y);
    return;
  }

  if (apply_scaled_home_icon(geometry, src)) {
    const lv_image_dsc_t *scaled = (const lv_image_dsc_t *)lv_img_get_src(obj);
    lv_obj_set_size(obj, scaled->header.w, scaled->header.h);
  } else {
    lv_obj_set_size(obj, src->header.w, src->header.h);
  }
  lv_obj_set_pos(obj, geometry->x, geometry->y);
  lv_img_set_pivot(obj, 0, 0);
  lv_img_set_zoom(obj, LV_IMG_ZOOM_NONE);
#else
  lv_obj_set_pos(obj, geometry->x, geometry->y);
  lv_obj_set_style_transform_scale_x(obj, geometry->scale_x, LV_PART_MAIN);
  lv_obj_set_style_transform_scale_y(obj, geometry->scale_y, LV_PART_MAIN);
#endif
}

void app_ui_home_labels_move_foreground(void) {
  lv_obj_t *labels[] = {
      objects.label_icon_6, objects.label_icon_5, objects.label_icon_4,
      objects.label_icon,   objects.label_icon_1, objects.label_icon_2,
      objects.label_icon_3,
  };
  for (size_t i = 0; i < sizeof(labels) / sizeof(labels[0]); i++) {
    if (labels[i]) {
      lv_obj_move_foreground(labels[i]);
    }
  }
}

void app_ui_home_icon_apply_geometry(void) {
#if LVGL_VERSION_MAJOR == 8
  if (objects.image_icon) {
    const lv_image_dsc_t *src =
        (const lv_image_dsc_t *)lv_img_get_src(objects.image_icon);
    if (src) {
      lv_obj_set_size(objects.image_icon, src->header.w, src->header.h);
    }
    lv_obj_set_pos(objects.image_icon, 510, 80);
    lv_img_set_pivot(objects.image_icon, 0, 0);
    lv_img_set_zoom(objects.image_icon, LV_IMG_ZOOM_NONE);
  }
#endif

  for (size_t i = 0;
       i < sizeof(s_home_icon_geometries) / sizeof(s_home_icon_geometries[0]);
       i++) {
    set_home_icon_geometry(&s_home_icon_geometries[i]);
  }
  app_ui_home_labels_move_foreground();
}

static lv_obj_t *create_degree_marker(lv_obj_t *parent, int32_t x, int32_t y,
                                      lv_color_t color) {
  lv_obj_t *obj = lv_obj_create(parent);
  lv_obj_set_pos(obj, x, y);
  lv_obj_set_size(obj, 6, 6);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_border_width(obj, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(obj, color, LV_PART_MAIN);
  lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, LV_PART_MAIN);
  lv_obj_set_style_pad_all(obj, 0, LV_PART_MAIN);
  return obj;
}

static void create_main_screen(void) {
  lv_obj_t *obj = lv_obj_create(NULL);
  objects.main = obj;
  lv_obj_set_pos(obj, 0, 0);
  lv_obj_set_size(obj, 1280, 452);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(obj, lv_color_hex(0xffffff), LV_PART_MAIN);
  lv_obj_set_style_bg_image_src(obj, app_assets_get_image(APP_IMAGE_BLACKGRAND),
                                LV_PART_MAIN);

  objects.label_status = create_label(obj, 480, 0, 320, HOME_FONT25_LABEL_H, "",
                                      lv_color_hex(0xffffff), font20(),
                                      LV_TEXT_ALIGN_CENTER);
  // 🐛 设计稿默认带白色背景, 主屏会闪出 320x25 白条; 该 label 始终隐藏, 关掉背景
  lv_obj_set_style_bg_opa(objects.label_status, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_add_flag(objects.label_status, LV_OBJ_FLAG_HIDDEN);

  objects.image_icon = create_image(obj, 510, 80, APP_IMAGE_WEATHER);
  objects.label_icon = create_label(obj, 590, 352, 100, HOME_FONT25_LABEL_H, "时钟天气",
                                    lv_color_hex(0xffffff), font20(),
                                    LV_TEXT_ALIGN_CENTER);
  objects.image_weather = create_image(obj, 135, 8, APP_IMAGE_PARTLY_CLOUDY);
  objects.label_week = create_label(obj, 8, 60, 300, 32, "--月--日  星期-",
                                    lv_color_hex(0xc5c5c5), font20(),
                                    LV_TEXT_ALIGN_LEFT);
  lv_label_set_long_mode(objects.label_week, LV_LABEL_LONG_CLIP);
  objects.label2_time = create_label(obj, 0, 13, 135, 40, "--:--",
                                     lv_color_hex(0xffffff), font40(),
                                     LV_TEXT_ALIGN_CENTER);
  objects.label2_temperature = create_label(obj, 178, 21, 50, HOME_FONT25_LABEL_H, "-",
                                            lv_color_hex(0xc5c5c5), font20(),
                                            LV_TEXT_ALIGN_RIGHT);
  objects.label2_temperature_degree =
      create_degree_marker(obj, 235, 22, lv_color_hex(0xc5c5c5));

  objects.image_icon_1 = create_image(obj, 770, 104, APP_IMAGE_CHART);

  objects.image_icon_2 = create_image(obj, 977, 153, APP_IMAGE_GAME);

  objects.image_icon_3 = create_image(obj, 1143, 192, APP_IMAGE_SETTINGS);

  objects.label_icon_1 = create_label(obj, 827, 364, 100, HOME_FONT25_LABEL_H, "股票",
                                      lv_color_hex(0xffffff), font20(),
                                      LV_TEXT_ALIGN_CENTER);
  objects.label_icon_2 = create_label(obj, 1008, 377, 100, HOME_FONT25_LABEL_H, "游戏",
                                      lv_color_hex(0xffffff), font20(),
                                      LV_TEXT_ALIGN_CENTER);
  objects.label_icon_3 = create_label(obj, 1162, 390, 100, HOME_FONT25_LABEL_H, "设置",
                                      lv_color_hex(0xffffff), font20(),
                                      LV_TEXT_ALIGN_CENTER);

  objects.image_icon_4 = create_image(obj, 310, 106, APP_IMAGE_MESSAGE);

  objects.image_icon_5 = create_image(obj, 131, 139, APP_IMAGE_MUSIC);

  objects.image_icon_6 = create_image(obj, 3, 196, APP_IMAGE_DEVICE);

  objects.label_icon_4 = create_label(obj, 358, 364, 100, HOME_FONT25_LABEL_H, "AI聊天",
                                      lv_color_hex(0xffffff), font20(),
                                      LV_TEXT_ALIGN_CENTER);
  objects.label_icon_5 = create_label(obj, 164, 377, 120, HOME_FONT25_LABEL_H, "音乐频谱",
                                      lv_color_hex(0xffffff), font20(),
                                      LV_TEXT_ALIGN_CENTER);
  objects.label_icon_6 = create_label(obj, 18, 390, 100, HOME_FONT25_LABEL_H, "副屏",
                                      lv_color_hex(0xffffff), font20(),
                                      LV_TEXT_ALIGN_CENTER);

  objects.panel1 = lv_obj_create(obj);
  lv_obj_set_pos(objects.panel1, 340, 76);
  lv_obj_set_size(objects.panel1, 600, 300);
  lv_obj_set_style_bg_color(objects.panel1, lv_color_hex(0x000000),
                            LV_PART_MAIN);
  lv_obj_set_style_bg_opa(objects.panel1, 200, LV_PART_MAIN);
  lv_obj_set_style_radius(objects.panel1, 30, LV_PART_MAIN);
  lv_obj_set_style_shadow_width(objects.panel1, 50, LV_PART_MAIN);
  lv_obj_set_style_border_width(objects.panel1, 0, LV_PART_MAIN);

  objects.obj0 = lv_keyboard_create(objects.panel1);
  lv_obj_set_pos(objects.obj0, 69, 117);
  lv_obj_set_size(objects.obj0, 423, 143);
  lv_keyboard_set_mode(objects.obj0, LV_KEYBOARD_MODE_NUMBER);
  lv_obj_set_style_bg_color(objects.obj0, lv_color_hex(0x040404),
                            LV_PART_MAIN);
  lv_obj_set_style_bg_opa(objects.obj0, 20, LV_PART_MAIN);

  objects.label_status_1 = create_label(objects.panel1, 120, -4, 320, HOME_FONT25_LABEL_H,
                                        "配网设置", lv_color_hex(0xffffff),
                                        font20(), LV_TEXT_ALIGN_CENTER);
  lv_obj_set_style_bg_color(objects.label_status_1, lv_color_hex(0xffffff),
                            LV_PART_MAIN);

  objects.image_weather_1 = create_image(obj, 1212, 11, APP_IMAGE_WIFI_4);
  objects.image_weather_2 = create_image(obj, 530, 88, APP_IMAGE_WIFI_4);
  app_ui_home_icon_apply_geometry();
}

void app_ui_tick(void) {}

void app_ui_init(void) {
  lv_display_t *dispp = lv_display_get_default();
  lv_theme_t *theme = lv_theme_default_init(
      dispp, lv_palette_main(LV_PALETTE_BLUE), lv_palette_main(LV_PALETTE_RED),
      false, LV_FONT_DEFAULT);
  lv_display_set_theme(dispp, theme);

  create_main_screen();
  lv_screen_load(objects.main);
  app_ui_tick();
#if LVGL_VERSION_MAJOR == 8
  prewarm_home_icon_scale_cache();
#endif
  log_home_font_state_once();
}
