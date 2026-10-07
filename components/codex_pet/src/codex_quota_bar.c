/* SPDX-License-Identifier: Apache-2.0 */

#include "codex_quota_bar.h"

#define QBAR_H 12
#define QBAR_SHINE_W 44
#define QBAR_FILL_ANIM_MS 700
#define QBAR_SHINE_ANIM_MS 900
/* 常驻特效: 高光循环扫过 + 几粒光点以不同速度漂移; 速度随能量档位缩放。 */
#define QBAR_BOOST_SWEEP_DELAY_MS 1400
#define QBAR_DOT_COUNT 3
#define QBAR_DOT_SIZE 4
#define QBAR_ENERGY_MAX CODEX_QUOTA_BAR_ENERGY_MAX

typedef struct {
    lv_obj_t *shine;
    lv_obj_t *dots[QBAR_DOT_COUNT];
    int32_t fill_w;
    int value;
    int level;   /* 0 静态, 1..6 越高越快, 6 (Ultra) = 狂暴配色 */
    bool fast;
} qbar_ctx_t;

static const uint32_t DOT_PERIOD_MS[QBAR_DOT_COUNT] = {2600, 3400, 4300};
static const int32_t DOT_Y[QBAR_DOT_COUNT] = {2, QBAR_H - QBAR_DOT_SIZE - 2, 4};
/* 各档速度系数 (千分比): 时长 = 基准 × 系数 / 1000。0 表示不做常驻动效。
 * 前四档沿用原值; 极高/Max/Ultra 依次加快, Ultra 保持原最高档 380 的观感再快一点。 */
static const uint16_t LEVEL_SPEED_PERMILLE[QBAR_ENERGY_MAX + 1] = {0, 1600, 1000, 650, 480, 380, 300};

static uint32_t scaled_ms(const qbar_ctx_t *ctx, uint32_t base_ms) {
    uint32_t permille = LEVEL_SPEED_PERMILLE[ctx->level < 0 ? 0 :
                        (ctx->level > QBAR_ENERGY_MAX ? QBAR_ENERGY_MAX : ctx->level)];
    if (permille == 0) permille = 1000;
    if (ctx->fast) permille = permille * 3 / 4;  /* 倍速再快 25% */
    uint32_t ms = base_ms * permille / 1000;
    return ms < 220 ? 220 : ms;
}

static void obj_x_cb(void *var, int32_t v) {
    lv_obj_set_x((lv_obj_t *)var, v);
}

static void shine_done_cb(lv_anim_t *a) {
    lv_obj_add_flag((lv_obj_t *)a->var, LV_OBJ_FLAG_HIDDEN);
}

static void on_bar_delete(lv_event_t *e) {
    lv_obj_t *bar = lv_event_get_target_obj(e);
    qbar_ctx_t *ctx = lv_obj_get_user_data(bar);
    if (!ctx) return;
    lv_anim_delete(ctx->shine, obj_x_cb);
    for (int i = 0; i < QBAR_DOT_COUNT; ++i) lv_anim_delete(ctx->dots[i], obj_x_cb);
    lv_free(ctx);
}

static void stop_boost_anims(qbar_ctx_t *ctx) {
    lv_anim_delete(ctx->shine, obj_x_cb);
    lv_obj_add_flag(ctx->shine, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < QBAR_DOT_COUNT; ++i) {
        lv_anim_delete(ctx->dots[i], obj_x_cb);
        lv_obj_add_flag(ctx->dots[i], LV_OBJ_FLAG_HIDDEN);
    }
}

/* 常驻特效只覆盖已填充区域; 填充太窄就不显示, 免得光点挤成一团。 */
static void start_boost_anims(qbar_ctx_t *ctx) {
    stop_boost_anims(ctx);
    if (ctx->fill_w <= QBAR_SHINE_W) return;

    lv_obj_set_x(ctx->shine, -QBAR_SHINE_W);
    lv_obj_clear_flag(ctx->shine, LV_OBJ_FLAG_HIDDEN);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, ctx->shine);
    lv_anim_set_exec_cb(&a, obj_x_cb);
    lv_anim_set_values(&a, -QBAR_SHINE_W, ctx->fill_w);
    lv_anim_set_duration(&a, scaled_ms(ctx, QBAR_SHINE_ANIM_MS));
    lv_anim_set_repeat_delay(&a, scaled_ms(ctx, QBAR_BOOST_SWEEP_DELAY_MS));
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);

    int32_t span = ctx->fill_w - QBAR_DOT_SIZE;
    for (int i = 0; i < QBAR_DOT_COUNT; ++i) {
        lv_obj_t *dot = ctx->dots[i];
        lv_obj_set_pos(dot, 0, DOT_Y[i]);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_HIDDEN);
        lv_anim_t d;
        lv_anim_init(&d);
        lv_anim_set_var(&d, dot);
        lv_anim_set_exec_cb(&d, obj_x_cb);
        /* 各粒起点错开, 避免同时从左边缘出发 */
        lv_anim_set_values(&d, 0, span);
        lv_anim_set_duration(&d, scaled_ms(ctx, DOT_PERIOD_MS[i]));
        lv_anim_set_delay(&d, scaled_ms(ctx, (uint32_t)i * 500u));
        lv_anim_set_repeat_count(&d, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_path_cb(&d, lv_anim_path_linear);
        lv_anim_start(&d);
    }
}

/* 剩余量档位配色: >50 蓝, 20~50 琥珀, <=20 红, 与低额度提示音阈值一致;
 * 能量 Ultra 档时无视剩余量, 用红→品红的狂暴配色。 */
static void apply_level_colors(lv_obj_t *bar, int value) {
    const qbar_ctx_t *ctx = lv_obj_get_user_data(bar);
    uint32_t start, end;
    if (ctx && ctx->level >= QBAR_ENERGY_MAX) {
        start = 0xEF4444;
        end = 0xD946EF;
    } else if (value <= 20) {
        start = 0xEF4444;
        end = 0xF87171;
    } else if (value <= 50) {
        start = 0xF59E0B;
        end = 0xFBBF24;
    } else {
        start = 0x2563EB;
        end = 0x60A5FA;
    }
    lv_obj_set_style_bg_color(bar, lv_color_hex(start), LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_color(bar, lv_color_hex(end), LV_PART_INDICATOR);
}

lv_obj_t *codex_quota_bar_create(lv_obj_t *parent) {
    lv_obj_t *bar = lv_bar_create(parent);
    lv_obj_set_size(bar, LV_PCT(100), QBAR_H);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0xE0E7FF), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(bar, QBAR_H / 2, 0);
    lv_obj_set_style_clip_corner(bar, true, 0);
    lv_obj_set_style_radius(bar, QBAR_H / 2, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_dir(bar, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
    /* lv_bar 的 LV_ANIM_ON 填充时长取自样式 anim_duration。 */
    lv_obj_set_style_anim_duration(bar, QBAR_FILL_ANIM_MS, 0);
    lv_bar_set_range(bar, 0, 100);
    lv_bar_set_value(bar, 0, LV_ANIM_OFF);
    apply_level_colors(bar, 100);

    /* 高光: 一条半透明白色窄带, 更新时从左扫到填充末端后隐藏。
     * 作为 bar 的子对象会被裁剪在轨道内; 扫动终点不越过填充区。 */
    qbar_ctx_t *ctx = lv_malloc_zeroed(sizeof(*ctx));
    if (!ctx) return bar;
    ctx->value = 100;

    lv_obj_t *shine = lv_obj_create(bar);
    lv_obj_remove_style_all(shine);
    lv_obj_set_size(shine, QBAR_SHINE_W, QBAR_H);
    lv_obj_set_style_bg_color(shine, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(shine, LV_OPA_50, 0);
    lv_obj_set_style_radius(shine, QBAR_H / 2, 0);
    lv_obj_add_flag(shine, LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_clear_flag(shine, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    ctx->shine = shine;

    for (int i = 0; i < QBAR_DOT_COUNT; ++i) {
        lv_obj_t *dot = lv_obj_create(bar);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, QBAR_DOT_SIZE, QBAR_DOT_SIZE);
        lv_obj_set_style_bg_color(dot, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_80, 0);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_add_flag(dot, LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        ctx->dots[i] = dot;
    }
    lv_obj_set_user_data(bar, ctx);
    lv_obj_add_event_cb(bar, on_bar_delete, LV_EVENT_DELETE, NULL);
    return bar;
}

void codex_quota_bar_set_value(lv_obj_t *bar, int value) {
    if (!bar) return;
    if (value < 0) value = 0;
    if (value > 100) value = 100;
    qbar_ctx_t *ctx = lv_obj_get_user_data(bar);
    if (!ctx) return;
    int32_t fill_w = lv_obj_get_width(bar) * value / 100;
    if (ctx->value == value && ctx->fill_w == fill_w) return;
    apply_level_colors(bar, value);
    lv_bar_set_value(bar, value, LV_ANIM_ON);

    ctx->value = value;
    lv_obj_update_layout(bar);
    ctx->fill_w = lv_obj_get_width(bar) * value / 100;
    if (ctx->level > 0) {
        start_boost_anims(ctx);
        return;
    }
    stop_boost_anims(ctx);
    if (ctx->fill_w <= QBAR_SHINE_W) return;
    lv_obj_set_x(ctx->shine, -QBAR_SHINE_W);
    lv_obj_clear_flag(ctx->shine, LV_OBJ_FLAG_HIDDEN);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, ctx->shine);
    lv_anim_set_exec_cb(&a, obj_x_cb);
    lv_anim_set_values(&a, -QBAR_SHINE_W, ctx->fill_w - QBAR_SHINE_W);
    lv_anim_set_duration(&a, QBAR_SHINE_ANIM_MS);
    lv_anim_set_delay(&a, QBAR_FILL_ANIM_MS);  /* 等填充到位再扫 */
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_set_completed_cb(&a, shine_done_cb);
    lv_anim_start(&a);
}

void codex_quota_bar_set_energy(lv_obj_t *bar, int level, bool fast) {
    if (!bar) return;
    qbar_ctx_t *ctx = lv_obj_get_user_data(bar);
    if (!ctx) return;
    if (level < 0) level = 0;
    if (level > QBAR_ENERGY_MAX) level = QBAR_ENERGY_MAX;
    if (ctx->level == level && ctx->fast == fast) return;
    ctx->level = level;
    ctx->fast = fast;
    apply_level_colors(bar, ctx->value);
    if (level > 0) {
        start_boost_anims(ctx);
    } else {
        stop_boost_anims(ctx);
    }
}
