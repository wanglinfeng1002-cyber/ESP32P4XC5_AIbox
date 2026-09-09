// -*- coding: utf-8 -*-
#include "home_icon_nav.h"

#include <stdint.h>

#include "app_assets.h"
#include "app_page_catalog.h"
#include "app_task_manager.h"
#include "app_ui.h"
#include "esp_log.h"
#include "lvgl.h"

static const char *TAG = "home_nav";

typedef struct {
  lv_obj_t *image;
  lv_obj_t *label;
} home_icon_slot_t;

#define HOME_SLOT_COUNT 7
#define HOME_CENTER_SLOT 3

static int32_t s_first_index = 0;
static home_icon_nav_blocked_cb_t s_blocked_cb = NULL;
static bool s_active = true;

static int32_t home_icon_count(void) {
  return (int32_t)app_page_catalog_home_nav_count();
}

static int32_t wrap_icon_index(int32_t index) {
  const int32_t count = home_icon_count();
  if (count <= 0) {
    return 0;
  }
  while (index < 0) index += count;
  while (index >= count) index -= count;
  return index;
}

static const app_page_descriptor_t *home_item_at(int32_t index) {
  return app_page_catalog_home_nav_get((size_t)wrap_icon_index(index));
}

static void get_slots(home_icon_slot_t slots[HOME_SLOT_COUNT]) {
  slots[0] = (home_icon_slot_t){objects.image_icon_6, objects.label_icon_6};
  slots[1] = (home_icon_slot_t){objects.image_icon_5, objects.label_icon_5};
  slots[2] = (home_icon_slot_t){objects.image_icon_4, objects.label_icon_4};
  slots[3] = (home_icon_slot_t){objects.image_icon, objects.label_icon};
  slots[4] = (home_icon_slot_t){objects.image_icon_1, objects.label_icon_1};
  slots[5] = (home_icon_slot_t){objects.image_icon_2, objects.label_icon_2};
  slots[6] = (home_icon_slot_t){objects.image_icon_3, objects.label_icon_3};
}

static void set_slot(const home_icon_slot_t *slot, int32_t item_index) {
  if (!slot || (!slot->image && !slot->label)) {
    return;
  }
  const app_page_descriptor_t *item = home_item_at(item_index);
  if (!item) {
    return;
  }

  if (slot->image) {
    const lv_image_dsc_t *src = app_assets_get_image(item->home_icon);
    lv_image_set_src(slot->image, src);
    if (src) {
      lv_obj_set_size(slot->image, src->header.w, src->header.h);
    }
  }
  if (slot->label) {
    lv_obj_set_style_text_font(slot->label, app_assets_font_ui_25(),
                               LV_PART_MAIN);
    lv_label_set_text(slot->label, item->home_label);
  }
}

void home_icon_nav_refresh(void) {
  static bool logged_once = false;
  home_icon_slot_t slots[HOME_SLOT_COUNT];
  get_slots(slots);
  for (int32_t i = 0; i < HOME_SLOT_COUNT; i++) {
    set_slot(&slots[i], s_first_index + i);
  }
  app_ui_home_icon_apply_geometry();
  // ⚡ 这里原本整屏 lv_obj_invalidate(screen)，注释理由是"多张透明图片同时更新，
  //    整屏刷可减少分块撕裂感"。但那是背景还带 alpha 时的顾虑——背景现在是不透明
  //    RGB888（见 tools/gen_static_images.py），且 LVGL 在 set_src / set_pos /
  //    transform_scale 变化时本就会自动失效旧区和新区，整屏刷属于纯粹放大重绘面积：
  //    1280x452 全屏一帧要搬约 8.5MB PSRAM，而 DSI 常驻已占掉 81.6MB/s。
  if (!logged_once) {
    logged_once = true;
    for (int32_t i = 0; i < HOME_SLOT_COUNT; i++) {
      ESP_LOGI(TAG, "🏷️ 主页导航标签自检: slot=%ld text=%s font=%p",
               (long)i, slots[i].label ? lv_label_get_text(slots[i].label)
                                        : "(null)",
               slots[i].label ? lv_obj_get_style_text_font(slots[i].label,
                                                            LV_PART_MAIN)
                              : NULL);
    }
  }
}

static int32_t get_center_item_index(void) {
  return wrap_icon_index(s_first_index + HOME_CENTER_SLOT);
}

static bool is_navigation_blocked(void) {
  if (!s_active) {
    return true;
  }
  if (app_task_manager_current_page() != APP_PAGE_HOME) {
    return true;
  }
  return s_blocked_cb ? s_blocked_cb() : false;
}

static int32_t normalize_delta(int32_t delta) {
  /* 🎮 所有入口统一限制为单步切换，避免滑动释放误触侧边图标后一次跳多格 */
  if (delta > 0) return 1;
  if (delta < 0) return -1;
  return 0;
}

static void select_delta(int32_t delta) {
  int32_t requested_delta = delta;
  delta = normalize_delta(delta);
  if (delta == 0) {
    return;
  }
  int32_t prev = s_first_index;
  s_first_index = wrap_icon_index(s_first_index + delta);
  int32_t center_item = get_center_item_index();
  const app_page_descriptor_t *center = home_item_at(center_item);
  ESP_LOGI(TAG,
           "🔍 图标切换 delta=%+ld request=%+ld first:%ld->%ld center=%ld(%s)",
           (long)delta, (long)requested_delta, (long)prev,
           (long)s_first_index, (long)center_item,
           center ? center->home_label : "unknown");
  home_icon_nav_refresh();
}

static void gesture_cb(lv_event_t *e) {
  if (!s_active || app_task_manager_current_page() != APP_PAGE_HOME) {
    lv_event_stop_bubbling(e);
    return;
  }
  if (s_blocked_cb && s_blocked_cb()) {
    lv_event_stop_bubbling(e);
    lv_indev_t *active_indev = lv_indev_active();
    if (active_indev) {
      lv_indev_wait_release(active_indev);
    }
    return;
  }

  lv_indev_t *indev = lv_indev_active();
  if (!indev) return;
  lv_dir_t dir = lv_indev_get_gesture_dir(indev);
  if (dir != LV_DIR_LEFT && dir != LV_DIR_RIGHT) return;
  select_delta(dir == LV_DIR_LEFT ? 1 : -1);
  lv_indev_wait_release(indev);
}

static void click_cb(lv_event_t *e) {
  if (is_navigation_blocked()) {
    lv_event_stop_bubbling(e);
    return;
  }

  int32_t slot_index = (int32_t)(uintptr_t)lv_event_get_user_data(e);
  if (slot_index != HOME_CENTER_SLOT) {
    select_delta(slot_index - HOME_CENTER_SLOT);
    return;
  }

  int32_t center_item = get_center_item_index();
  const app_page_descriptor_t *item = home_item_at(center_item);
  if (!item) {
    return;
  }

  ESP_LOGI(TAG, "🖱️ 主页中心图标点击: index=%ld label=%s",
           (long)center_item, item->home_label);
  ESP_LOGI(TAG, "🚀 打开页面: %s(%s)", item->title, item->name);
  app_task_manager_request_switch(item->page);
}

static void prepare_touch_target(lv_obj_t *obj, int32_t slot_index) {
  if (!obj) return;
  lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_ext_click_area(obj, 16);
  lv_obj_add_event_cb(obj, click_cb, LV_EVENT_CLICKED,
                      (void *)(uintptr_t)slot_index);
}

void home_icon_nav_init(home_icon_nav_blocked_cb_t blocked_cb) {
  s_blocked_cb = blocked_cb;
  s_active = true;

  lv_obj_t *screen = objects.main ? objects.main : lv_screen_active();
  lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(screen, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(screen, gesture_cb, LV_EVENT_GESTURE, NULL);

  home_icon_slot_t slots[HOME_SLOT_COUNT];
  get_slots(slots);
  for (int32_t i = 0; i < HOME_SLOT_COUNT; i++) {
    prepare_touch_target(slots[i].image, i);
    prepare_touch_target(slots[i].label, i);
  }
  home_icon_nav_refresh();
}

void home_icon_nav_set_active(bool active) {
  if (s_active == active) {
    return;
  }
  s_active = active;
  ESP_LOGI(TAG, "%s主页图标导航", active ? "▶️ 恢复" : "⏸️ 暂停");
  if (active) {
    home_icon_nav_refresh();
  }
}
