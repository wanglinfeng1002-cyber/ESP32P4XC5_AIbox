// -*- coding: utf-8 -*-
#include "desktop_theme.h"
#include "studio_style.h"

#include <stddef.h>
#include <stdint.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "desktop_theme";

enum { WALL_W = 1280, WALL_H = 452, WALL_BYTES = WALL_W * WALL_H * 2,
       ICON_SIDE = 144,
       ROOM_OFFSET = WALL_BYTES, ROOM_BYTES = 960 * 113,
       SHELF_OFFSET = ROOM_OFFSET + ROOM_BYTES, SHELF_BYTES = 1920 * 226 };

extern const uint8_t desk_studio_art[];

#define WALL(data_) { .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, \
    .w = WALL_W, .h = WALL_H, .stride = WALL_W * 2 }, .data_size = WALL_BYTES, .data = data_ }

// 六个中心依次对应原画里的频谱、聊天、时钟、股票、游戏和配网摆件。
static const desktop_theme_t studio = {
    .ink = 0x412D20, .caption_ink = 0x422917,
    .centers = {129, 334, 528, 727, 943, 1159}, .caption_y = 386,
    .wallpaper = WALL(desk_studio_art)
};

// 纸墙渐变使用 RGB888，避免小图放大后出现 RGB565 色阶。
static const lv_image_dsc_t studio_room = {
    .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB888,
                .w = 320, .h = 113, .stride = 960 },
    .data_size = ROOM_BYTES,
    .data = desk_studio_art + ROOM_OFFSET
};

static const lv_image_dsc_t game_shelf = {
    .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB888,
                .w = 640, .h = 226, .stride = 1920 },
    .data_size = SHELF_BYTES,
    .data = desk_studio_art + SHELF_OFFSET
};

static lv_image_dsc_t s_room_cache;
static lv_image_dsc_t s_shelf_cache;

// 将整倍缩小的背景图一次性双线性预放大到 PSRAM，避免每个脏区重绘都做 CPU 软件缩放。
static const lv_image_dsc_t *prescale_rgb888_scene(const lv_image_dsc_t *src,
                                                   lv_image_dsc_t *cache,
                                                   uint32_t factor,
                                                   const char *name) {
    if (cache->data != NULL) {
        return cache;
    }
    if (!src || !src->data || factor < 2 || (factor & (factor - 1)) != 0) {
        return NULL;
    }
    const uint32_t src_w = src->header.w;
    const uint32_t src_h = src->header.h;
    const uint32_t dst_w = src_w * factor;
    const uint32_t dst_h = src_h * factor;
    const size_t bytes = (size_t)dst_w * dst_h * 3u;
    uint8_t *buf = (uint8_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        ESP_LOGW(TAG, "⚠️ PSRAM 预缩放缓存分配失败(%s, %u B)，退回实时缩放",
                 name, (unsigned)bytes);
        return NULL;
    }

    const int64_t t0 = esp_timer_get_time();
    const uint32_t step = 256u / factor;
    const int32_t half_bias = (int32_t)(step / 2u) - 128;
    const uint32_t src_stride = src->header.stride;
    const uint8_t *src_data = src->data;

    for (uint32_t y = 0; y < dst_h; ++y) {
        int32_t sy_fp = (int32_t)(y * step) + half_bias;
        if (sy_fp < 0) sy_fp = 0;
        uint32_t y0 = (uint32_t)(sy_fp >> 8);
        uint32_t y1 = y0 + 1;
        uint32_t fy = (uint32_t)(sy_fp & 0xFF);
        if (y1 >= src_h) {
            y0 = src_h - 1;
            y1 = src_h - 1;
            fy = 0;
        }
        const uint8_t *row0 = src_data + (size_t)y0 * src_stride;
        const uint8_t *row1 = src_data + (size_t)y1 * src_stride;
        uint8_t *out = buf + (size_t)y * dst_w * 3u;
        const uint32_t ify = 256u - fy;

        for (uint32_t x = 0; x < dst_w; ++x) {
            int32_t sx_fp = (int32_t)(x * step) + half_bias;
            if (sx_fp < 0) sx_fp = 0;
            uint32_t x0 = (uint32_t)(sx_fp >> 8);
            uint32_t x1 = x0 + 1;
            uint32_t fx = (uint32_t)(sx_fp & 0xFF);
            if (x1 >= src_w) {
                x0 = src_w - 1;
                x1 = src_w - 1;
                fx = 0;
            }
            const uint32_t ifx = 256u - fx;
            const uint32_t w00 = ifx * ify;
            const uint32_t w10 = fx * ify;
            const uint32_t w01 = ifx * fy;
            const uint32_t w11 = fx * fy;
            const uint8_t *p00 = row0 + x0 * 3u;
            const uint8_t *p10 = row0 + x1 * 3u;
            const uint8_t *p01 = row1 + x0 * 3u;
            const uint8_t *p11 = row1 + x1 * 3u;
            out[0] = (uint8_t)((p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11 + 32768u) >> 16);
            out[1] = (uint8_t)((p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11 + 32768u) >> 16);
            out[2] = (uint8_t)((p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11 + 32768u) >> 16);
            out += 3;
        }
    }

    cache->header.magic = LV_IMAGE_HEADER_MAGIC;
    cache->header.cf = LV_COLOR_FORMAT_RGB888;
    cache->header.w = dst_w;
    cache->header.h = dst_h;
    cache->header.stride = dst_w * 3u;
    cache->data_size = bytes;
    cache->data = buf;
    ESP_LOGI(TAG, "✅ 背景预缩放缓存就绪: %s (%ux%u, %u KB, 用时 %lld ms)",
             name, (unsigned)dst_w, (unsigned)dst_h, (unsigned)(bytes / 1024u),
             (long long)((esp_timer_get_time() - t0) / 1000));
    return cache;
}

const lv_image_dsc_t *studio_robot_portrait(void) {
    static const lv_image_dsc_t portrait = {
        .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_ARGB8888,
                    .w = ICON_SIDE, .h = ICON_SIDE, .stride = ICON_SIDE * 4 },
        .data_size = ICON_SIDE * ICON_SIDE * 4,
        .data = desk_studio_art + SHELF_OFFSET + SHELF_BYTES
    };
    return &portrait;
}

static void place_scene(lv_obj_t *parent, const lv_image_dsc_t *scene, int scale) {
    lv_obj_t *image = lv_image_create(parent);
    lv_obj_add_flag(image, LV_OBJ_FLAG_FLOATING | LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_remove_flag(image, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_image_set_src(image, scene);
    lv_image_set_pivot(image, 0, 0);
    if (scale != LV_SCALE_NONE) {
        lv_image_set_scale(image, scale);
    }
    lv_obj_set_pos(image, 0, 0);
}

void studio_add_backdrop(lv_obj_t *parent) {
    const lv_image_dsc_t *cached = prescale_rgb888_scene(&studio_room, &s_room_cache, 4, "studio_room");
    if (cached) {
        place_scene(parent, cached, LV_SCALE_NONE);
    } else {
        place_scene(parent, &studio_room, 1024);
    }
}

void studio_add_game_shelf(lv_obj_t *parent) {
    const lv_image_dsc_t *cached = prescale_rgb888_scene(&game_shelf, &s_shelf_cache, 2, "game_shelf");
    if (cached) {
        place_scene(parent, cached, LV_SCALE_NONE);
    } else {
        place_scene(parent, &game_shelf, 512);
    }
}

const desktop_theme_t *desktop_theme_get(void) {
    return &studio;
}

const lv_image_dsc_t *desktop_default_icon(app_image_id_t id) {
    (void)id;
    return NULL;
}

#include "studio_wood.inc"

static void draw_scaled_surface(lv_event_t *event) {
    lv_obj_t *obj = lv_event_get_current_target(event);
    const lv_image_dsc_t *image = lv_event_get_user_data(event);
    if (!image || image->header.w == 0 || image->header.h == 0) {
        return;
    }
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    int32_t w = lv_area_get_width(&area);
    int32_t h = lv_area_get_height(&area);
    if (w <= 0 || h <= 0) {
        return;
    }
    lv_draw_image_dsc_t draw;
    lv_draw_image_dsc_init(&draw);
    draw.src = image;
    // 向上取整缩放系数，避免大面板右/下边缘因整数截断露出 1~3px 缝隙。
    draw.scale_x = (w * LV_SCALE_NONE + image->header.w - 1) / image->header.w;
    draw.scale_y = (h * LV_SCALE_NONE + image->header.h - 1) / image->header.h;
    draw.pivot = (lv_point_t){0, 0};
    // 木纹与象牙纸面属于低频柔和纹理，关闭软件双线性可明显降低重绘耗时。
    draw.antialias = false;
    if (image != &ivory_panel && (lv_obj_has_state(obj, LV_STATE_PRESSED) || lv_obj_has_state(obj, LV_STATE_DISABLED))) {
        draw.recolor = lv_color_hex(STUDIO_INK);
        draw.recolor_opa = LV_OPA_30;
    }
    area.x2 = area.x1 + image->header.w - 1;
    area.y2 = area.y1 + image->header.h - 1;
    lv_draw_image(lv_event_get_layer(event), &draw, &area);
}

void studio_add_wood_key(lv_obj_t *obj, studio_key_t material) {
    static const lv_image_dsc_t *const keys[] = {
        &wood_maple, &wood_clay, &wood_honey, &wood_sage, &wood_walnut
    };
    if (!obj || (unsigned)material >= (sizeof(keys) / sizeof(keys[0]))) {
        return;
    }
    lv_obj_add_event_cb(obj, draw_scaled_surface, LV_EVENT_DRAW_MAIN, (void *)keys[material]);
}

void studio_add_ivory_panel(lv_obj_t *obj) {
    if (!obj) {
        return;
    }
    // ivory_panel 为不透明 RGB888 矩形，开启圆角裁剪防止圆角容器四角溢出。
    lv_obj_set_style_clip_corner(obj, true, 0);
    lv_obj_add_event_cb(obj, draw_scaled_surface, LV_EVENT_DRAW_MAIN, (void *)&ivory_panel);
}
