/**
 * @file lv_dino_run.c
 * @brief 小恐龙跑酷 (1280x452 横屏) — 木雕桌面跑道
 *
 * 设计要点:
 *   - 角色与障碍使用暖木主题精灵。
 *   - 恐龙、仙人掌、翼龙、云朵和地面均为少量 lv_image 对象，减少矩形拼图对象带来的刷新压力。
 *   - 运行期只移动对象和切换图片源，不再重排大量子对象。
 */
#include "lv_dino_run.h"
#include "app_page_runtime.h"
#include "app_screen.h"
#include "app_assets.h"
#include "dino_assets.h"
#include "studio_style.h"
#include "lv_main_menu.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_log.h"
#include "esp_random.h"

static const char * TAG = "dino";

#define SCREEN_W       1280
#define SCREEN_H       452
#define GROUND_Y       388

#define DINO_X         110
#define DINO_W         56
#define DINO_H         60
#define GRAVITY        1
#define JUMP_VEL       (-18)

#define MAX_OBSTACLES  5
#define MAX_CLOUDS     3
#define GROUND_TILES   3

#define INIT_SPEED     6
#define MAX_SPEED      16

#define IMG_CACTUS_SMALL_W   22
#define IMG_CACTUS_SMALL_H   45
#define IMG_CACTUS_TALL_W    32
#define IMG_CACTUS_TALL_H    64
#define IMG_CACTUS_DOUBLE_W  64
#define IMG_CACTUS_DOUBLE_H  64
#define IMG_PTERA_W          59
#define IMG_PTERA_H          51
#define IMG_CLOUD_W          59
#define IMG_CLOUD_H          18
#define IMG_GROUND_W         768
#define IMG_GROUND_H         15

#define COLOR_BG       STUDIO_LINEN
#define COLOR_TEXT     STUDIO_INK
#define COLOR_TEXT_SUB STUDIO_MUTED
#define COLOR_BUTTON   STUDIO_WALNUT

static void label_fit_box(lv_obj_t * label, int32_t width, lv_text_align_t align) {
    lv_obj_set_width(label, width);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(label, align, 0);
}

typedef enum {
    OBS_CACTUS_SMALL = 0,
    OBS_CACTUS_TALL,
    OBS_CACTUS_DOUBLE,
    OBS_PTERA,
} obstacle_kind_t;

typedef struct {
    int x, y;
    int vy;
    bool jumping;
} dino_t;

typedef struct {
    int x, y, w, h;
    int hit_x0, hit_y0, hit_x1, hit_y1;
    bool active;
    obstacle_kind_t kind;
    int anim_phase;
    lv_obj_t * obj;
} obstacle_t;

typedef struct {
    int x, y, w;
    lv_obj_t * obj;
} scenery_t;

static lv_obj_t * s_root = NULL;
static lv_obj_t * s_dino = NULL;
static lv_obj_t * s_score_label = NULL;
static lv_obj_t * s_high_label = NULL;
static lv_obj_t * s_speed_label = NULL;
static lv_obj_t * s_status_label = NULL;
static lv_timer_t * s_timer = NULL;

static dino_t s_dino_state;
static obstacle_t s_obstacles[MAX_OBSTACLES];
static scenery_t s_clouds[MAX_CLOUDS];
static scenery_t s_ground_tiles[GROUND_TILES];

static int s_speed = INIT_SPEED;
static int s_score = 0;
static int s_high_score = 0;
static int s_spawn_cooldown = 64;
static int s_run_phase = 0;
static int s_dino_frame = -1;
static int s_anim_counter = 0;
static int s_frame = 0;
static int s_rendered_score = -1;
static int s_rendered_high_score = -1;
static int s_rendered_speed = -1;
static bool s_game_over = false;
static bool s_started = false;

static int rand_range(int lo, int hi) {
    return lo + (int)(esp_random() % (uint32_t)(hi - lo + 1));
}

static void invalidate_score_cache(void) {
    // 🧪 强制下一次刷新 HUD，避免重开游戏后沿用上一局的显示缓存。
    s_rendered_score = -1;
    s_rendered_high_score = -1;
    s_rendered_speed = -1;
}

static lv_obj_t * make_image(lv_obj_t * parent, const lv_image_dsc_t * src) {
    lv_obj_t * img = lv_image_create(parent);
    lv_image_set_src(img, src);
    lv_image_set_antialias(img, false);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    return img;
}

static void set_dino_frame(int frame) {
    if (!s_dino || s_dino_frame == frame) return;
    s_dino_frame = frame;
    if (frame == 0) {
        lv_image_set_src(s_dino, &dino_trex_still);
    } else if (frame == 1) {
        lv_image_set_src(s_dino, &dino_trex_run1);
    } else {
        lv_image_set_src(s_dino, &dino_trex_run2);
    }
}

static void update_score_labels(void) {
    char buf[28];
    if (s_score_label && s_rendered_score != s_score) {
        snprintf(buf, sizeof(buf), "%05d", s_score);
        lv_label_set_text(s_score_label, buf);
        s_rendered_score = s_score;
    }

    if (s_high_label && s_rendered_high_score != s_high_score) {
        snprintf(buf, sizeof(buf), "最高 %05d", s_high_score);
        lv_label_set_text(s_high_label, buf);
        s_rendered_high_score = s_high_score;
    }

    if (s_speed_label && s_rendered_speed != s_speed) {
        snprintf(buf, sizeof(buf), "速度 %02d", s_speed);
        lv_label_set_text(s_speed_label, buf);
        s_rendered_speed = s_speed;
    }
}

static void show_status(const char * text) {
    if (!s_status_label) return;
    lv_label_set_text(s_status_label, text);
    lv_obj_remove_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
}

static void hide_status(void) {
    if (s_status_label) lv_obj_add_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
}

static void hide_obstacle(int i) {
    s_obstacles[i].active = false;
    if (s_obstacles[i].obj) lv_obj_add_flag(s_obstacles[i].obj, LV_OBJ_FLAG_HIDDEN);
}

static obstacle_kind_t choose_obstacle_kind(void) {
    uint32_t r = esp_random() % 100;
    if (s_score > 650 && r < 22) return OBS_PTERA;
    if (r < 30) return OBS_CACTUS_SMALL;
    if (r < 68) return OBS_CACTUS_TALL;
    return OBS_CACTUS_DOUBLE;
}

static int next_spawn_cooldown(obstacle_kind_t kind) {
    int base = rand_range(66, 112) - (s_speed - INIT_SPEED) * 3;
    if (kind == OBS_CACTUS_DOUBLE) base += 8;
    if (kind == OBS_PTERA) base += 14;
    if (base < 44) base = 44;
    return base;
}

static void configure_obstacle(obstacle_t * obs, obstacle_kind_t kind) {
    obs->kind = kind;
    obs->anim_phase = -1;

    if (kind == OBS_CACTUS_SMALL) {
        lv_image_set_src(obs->obj, &dino_cactus_small);
        obs->w = IMG_CACTUS_SMALL_W;
        obs->h = IMG_CACTUS_SMALL_H;
        obs->y = GROUND_Y - obs->h + 1;
        obs->hit_x0 = 2;
        obs->hit_y0 = 1;
        obs->hit_x1 = obs->w - 2;
        obs->hit_y1 = obs->h - 1;
    } else if (kind == OBS_CACTUS_TALL) {
        lv_image_set_src(obs->obj, &dino_cactus_tall);
        obs->w = IMG_CACTUS_TALL_W;
        obs->h = IMG_CACTUS_TALL_H;
        obs->y = GROUND_Y - obs->h + 1;
        obs->hit_x0 = 3;
        obs->hit_y0 = 1;
        obs->hit_x1 = obs->w - 3;
        obs->hit_y1 = obs->h - 1;
    } else if (kind == OBS_CACTUS_DOUBLE) {
        lv_image_set_src(obs->obj, &dino_cactus_double);
        obs->w = IMG_CACTUS_DOUBLE_W;
        obs->h = IMG_CACTUS_DOUBLE_H;
        obs->y = GROUND_Y - obs->h + 1;
        obs->hit_x0 = 2;
        obs->hit_y0 = 1;
        obs->hit_x1 = obs->w - 3;
        obs->hit_y1 = obs->h - 1;
    } else {
        lv_image_set_src(obs->obj, &dino_ptera_1);
        obs->w = IMG_PTERA_W;
        obs->h = IMG_PTERA_H;
        obs->y = GROUND_Y - 118 - (s_score > 1200 ? rand_range(0, 24) : 0);
        obs->hit_x0 = 5;
        obs->hit_y0 = 8;
        obs->hit_x1 = obs->w - 4;
        obs->hit_y1 = obs->h - 5;
    }

    lv_obj_set_pos(obs->obj, obs->x, obs->y);
}

static obstacle_kind_t spawn_obstacle(void) {
    obstacle_kind_t kind = choose_obstacle_kind();
    for (int i = 0; i < MAX_OBSTACLES; i++) {
        obstacle_t * obs = &s_obstacles[i];
        if (obs->active) continue;
        obs->x = SCREEN_W + 20;
        obs->active = true;
        configure_obstacle(obs, kind);
        lv_obj_remove_flag(obs->obj, LV_OBJ_FLAG_HIDDEN);
        return kind;
    }
    return kind;
}

static void update_dino(void) {
    if (s_dino_state.jumping) {
        s_dino_state.vy += GRAVITY;
        s_dino_state.y += s_dino_state.vy;
        if (s_dino_state.y >= GROUND_Y - DINO_H) {
            s_dino_state.y = GROUND_Y - DINO_H;
            s_dino_state.vy = 0;
            s_dino_state.jumping = false;
        }
    }
    if (s_dino) lv_obj_set_pos(s_dino, s_dino_state.x, s_dino_state.y);
}

static void update_dino_animation(void) {
    if (!s_dino) return;
    if (s_dino_state.jumping) {
        set_dino_frame(0);
        s_anim_counter = 0;
        return;
    }

    int tick = s_speed > 12 ? 4 : 5;
    if (++s_anim_counter < tick) return;
    s_anim_counter = 0;
    s_run_phase ^= 1;
    set_dino_frame(s_run_phase ? 2 : 1);
}

static void animate_ptera(obstacle_t * obs) {
    if (!obs || obs->kind != OBS_PTERA) return;
    int phase = (s_frame / 8) & 1;
    if (phase == obs->anim_phase) return;
    obs->anim_phase = phase;
    lv_image_set_src(obs->obj, phase ? &dino_ptera_2 : &dino_ptera_1);
}

static void update_obstacles(void) {
    for (int i = 0; i < MAX_OBSTACLES; i++) {
        obstacle_t * obs = &s_obstacles[i];
        if (!obs->active) continue;
        obs->x -= s_speed + (obs->kind == OBS_PTERA ? 1 : 0);
        if (obs->x + obs->w < 0) {
            hide_obstacle(i);
        } else {
            animate_ptera(obs);
            lv_obj_set_x(obs->obj, obs->x);
        }
    }
}

static void update_scenery(void) {
    for (int i = 0; i < GROUND_TILES; i++) {
        scenery_t * tile = &s_ground_tiles[i];
        tile->x -= s_speed;
        if (tile->x + tile->w < 0) tile->x += tile->w * GROUND_TILES;
        lv_obj_set_x(tile->obj, tile->x);
    }

    if ((s_frame % 3) != 0) return;
    int cloud_speed = 1 + (s_speed > 12 ? 1 : 0);
    for (int i = 0; i < MAX_CLOUDS; i++) {
        scenery_t * cloud = &s_clouds[i];
        cloud->x -= cloud_speed;
        if (cloud->x + cloud->w < 0) {
            cloud->x = SCREEN_W + rand_range(120, 360);
            cloud->y = rand_range(82, 164);
            lv_obj_set_y(cloud->obj, cloud->y);
        }
        lv_obj_set_x(cloud->obj, cloud->x);
    }
}

static bool check_collision(void) {
    int dx0 = s_dino_state.x + 8;
    int dy0 = s_dino_state.y + 6;
    int dx1 = s_dino_state.x + DINO_W - 6;
    int dy1 = s_dino_state.y + DINO_H - 4;

    for (int i = 0; i < MAX_OBSTACLES; i++) {
        obstacle_t * obs = &s_obstacles[i];
        if (!obs->active) continue;

        int ox0 = obs->x + obs->hit_x0;
        int oy0 = obs->y + obs->hit_y0;
        int ox1 = obs->x + obs->hit_x1;
        int oy1 = obs->y + obs->hit_y1;
        if (dx1 > ox0 && dx0 < ox1 && dy1 > oy0 && dy0 < oy1) {
            return true;
        }
    }
    return false;
}

static void do_jump(void) {
    if (s_dino_state.jumping) return;
    s_dino_state.vy = JUMP_VEL;
    s_dino_state.jumping = true;
    set_dino_frame(0);
}

static void timer_cb(lv_timer_t * t) {
    (void)t;
    if (s_game_over || !s_started) return;

    s_frame++;
    update_dino();
    update_dino_animation();
    update_scenery();
    update_obstacles();

    if (--s_spawn_cooldown <= 0) {
        obstacle_kind_t kind = spawn_obstacle();
        s_spawn_cooldown = next_spawn_cooldown(kind);
    }

    s_score++;
    if (s_score > s_high_score) s_high_score = s_score;
    bool speed_changed = false;
    if (s_score % 220 == 0 && s_speed < MAX_SPEED) {
        s_speed++;
        speed_changed = true;
    }
    if ((s_frame % 5) == 0 || speed_changed) update_score_labels();

    if (check_collision()) {
        s_game_over = true;
        update_score_labels();
        show_status("游戏结束  点击重开");
        ESP_LOGW(TAG, "⚠️ 小恐龙碰撞，分数=%d 最高=%d", s_score, s_high_score);
    }
}

static void screen_event_cb(lv_event_t * e) {
    lv_event_stop_bubbling(e);
    if (lv_event_get_code(e) != LV_EVENT_PRESSED) return;
    if (s_game_over) {
        ui_dino_run_reset();
        return;
    }
    if (!s_started) {
        s_started = true;
        hide_status();
        do_jump();
        ESP_LOGI(TAG, "🚀 小恐龙跑酷开始");
        return;
    }
    do_jump();
}

static void back_event_cb(lv_event_t * e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    app_back_to_menu();
}

void ui_dino_run_reset(void) {
    s_dino_state.x = DINO_X;
    s_dino_state.y = GROUND_Y - DINO_H;
    s_dino_state.vy = 0;
    s_dino_state.jumping = false;
    if (s_dino) {
        s_dino_frame = -1;
        set_dino_frame(0);
        lv_obj_set_pos(s_dino, s_dino_state.x, s_dino_state.y);
    }

    for (int i = 0; i < MAX_OBSTACLES; i++) hide_obstacle(i);

    s_speed = INIT_SPEED;
    s_score = 0;
    s_spawn_cooldown = 64;
    s_game_over = false;
    s_started = false;
    s_run_phase = 0;
    s_dino_frame = 0;
    s_anim_counter = 0;
    s_frame = 0;

    invalidate_score_cache();
    show_status("点击开始");
    update_score_labels();
}

void ui_dino_run_create(lv_obj_t * parent) {
    s_root = lv_obj_create(parent);
    lv_obj_set_size(s_root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_root, lv_color_hex(STUDIO_PAPER), 0);
    lv_obj_set_style_bg_grad_color(s_root, lv_color_hex(STUDIO_LINEN), 0);
    lv_obj_set_style_bg_grad_dir(s_root, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_root, 0, 0);
    lv_obj_set_style_pad_all(s_root, 0, 0);
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_foreground(s_root);
    // 50 FPS 跑酷使用暖纸渐变底色，避免每帧精灵移动都重绘全屏位图背景。
    lv_obj_add_event_cb(s_root, screen_event_cb, LV_EVENT_PRESSED, NULL);

    for (int i = 0; i < MAX_CLOUDS; i++) {
        s_clouds[i].x = 320 + i * 380;
        s_clouds[i].y = 86 + (i % 2) * 42;
        s_clouds[i].w = IMG_CLOUD_W;
        s_clouds[i].obj = make_image(s_root, &dino_cloud);
        lv_obj_set_pos(s_clouds[i].obj, s_clouds[i].x, s_clouds[i].y);
    }

    s_high_label = lv_label_create(s_root);
    lv_label_set_text(s_high_label, "最高 00000");
    lv_obj_set_style_text_color(s_high_label, lv_color_hex(COLOR_TEXT_SUB), 0);
    lv_obj_set_style_text_font(s_high_label, app_assets_font_ui_25(), 0);
    label_fit_box(s_high_label, 180, LV_TEXT_ALIGN_LEFT);
    lv_obj_align(s_high_label, LV_ALIGN_TOP_LEFT, 24, 16);

    s_score_label = lv_label_create(s_root);
    lv_label_set_text(s_score_label, "00000");
    lv_obj_set_style_text_color(s_score_label, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_set_style_text_font(s_score_label, app_assets_font_title_40(), 0);
    lv_obj_align(s_score_label, LV_ALIGN_TOP_MID, 0, 8);

    s_speed_label = lv_label_create(s_root);
    lv_label_set_text(s_speed_label, "速度 06");
    lv_obj_set_style_text_color(s_speed_label, lv_color_hex(COLOR_TEXT_SUB), 0);
    lv_obj_set_style_text_font(s_speed_label, app_assets_font_ui_25(), 0);
    label_fit_box(s_speed_label, 140, LV_TEXT_ALIGN_LEFT);
    lv_obj_align(s_speed_label, LV_ALIGN_TOP_LEFT, 230, 16);

    lv_obj_t * back_btn = lv_button_create(s_root);
    studio_add_wood_key(back_btn, STUDIO_KEY_WALNUT);
    lv_obj_set_size(back_btn, 110, 36);
    lv_obj_align(back_btn, LV_ALIGN_TOP_RIGHT, -16, 14);
    lv_obj_set_style_radius(back_btn, 4, 0);
    lv_obj_set_style_bg_color(back_btn, lv_color_hex(COLOR_BUTTON), 0);
    lv_obj_set_style_bg_color(back_btn, lv_color_hex(STUDIO_INK), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(back_btn, 0, 0);
    lv_obj_set_style_shadow_width(back_btn, 0, 0);
    lv_obj_add_event_cb(back_btn, back_event_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * back_text = lv_label_create(back_btn);
    lv_label_set_text(back_text, "菜单");
    lv_obj_set_style_text_color(back_text, lv_color_hex(STUDIO_PAPER), 0);
    lv_obj_set_style_text_font(back_text, app_assets_font_ui_25(), 0);
    label_fit_box(back_text, 92, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_style_pad_all(back_text, 0, 0);
    lv_obj_center(back_text);

    for (int i = 0; i < GROUND_TILES; i++) {
        s_ground_tiles[i].x = i * IMG_GROUND_W;
        s_ground_tiles[i].y = GROUND_Y - 8;
        s_ground_tiles[i].w = IMG_GROUND_W;
        s_ground_tiles[i].obj = make_image(s_root, &dino_ground);
        lv_obj_set_style_image_recolor(s_ground_tiles[i].obj, lv_color_hex(STUDIO_WALNUT), 0);
        lv_obj_set_style_image_recolor_opa(s_ground_tiles[i].obj, LV_OPA_COVER, 0);
        lv_obj_set_pos(s_ground_tiles[i].obj, s_ground_tiles[i].x, s_ground_tiles[i].y);
    }

    s_dino = make_image(s_root, &dino_trex_still);
    lv_obj_set_pos(s_dino, DINO_X, GROUND_Y - DINO_H);

    for (int i = 0; i < MAX_OBSTACLES; i++) {
        s_obstacles[i].obj = make_image(s_root, &dino_cactus_small);
        lv_obj_add_flag(s_obstacles[i].obj, LV_OBJ_FLAG_HIDDEN);
    }

    s_status_label = lv_label_create(s_root);
    lv_label_set_text(s_status_label, "点击开始");
    lv_obj_set_style_text_color(s_status_label, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_set_style_text_font(s_status_label, app_assets_font_title_40(), 0);
    label_fit_box(s_status_label, 760, LV_TEXT_ALIGN_CENTER);
    lv_obj_align(s_status_label, LV_ALIGN_CENTER, 0, -42);

    ui_dino_run_reset();
    s_timer = app_page_runtime_timer_create(APP_PAGE_GAME, timer_cb, 20, NULL);
    ESP_LOGI(TAG, "✅ 小恐龙跑酷已创建：木雕跑道");
}

void ui_dino_run_destroy(void) {
    if (s_timer) {
        app_page_runtime_timer_delete(&s_timer);
    }
    if (s_root) {
        lv_obj_delete(s_root);
        s_root = NULL;
    }
    s_dino = NULL;
    s_score_label = NULL;
    s_high_label = NULL;
    s_speed_label = NULL;
    s_status_label = NULL;
    for (int i = 0; i < MAX_OBSTACLES; i++) {
        s_obstacles[i].obj = NULL;
        s_obstacles[i].active = false;
    }
    for (int i = 0; i < MAX_CLOUDS; i++) s_clouds[i].obj = NULL;
    for (int i = 0; i < GROUND_TILES; i++) s_ground_tiles[i].obj = NULL;
}
