/* SPDX-License-Identifier: Apache-2.0 */

#include "codex_bubble.h"

#include <stdbool.h>
#include <string.h>

#include "esp_log.h"
#include "lvgl.h"

static const char *TAG = "codex_bubble";

#define BUBBLE_MIN_BODY_W 96
#define BUBBLE_MAX_BODY_W 210
#define BUBBLE_ROOT_EXTRA_W 32
#define BUBBLE_TAIL_SIZE 22
#define BUBBLE_PAD_X 10
#define BUBBLE_PAD_Y 6
#define BUBBLE_LABEL_H 24
#define BUBBLE_BODY_H 36
#define BUBBLE_TEXT_MAX_BYTES 384
/* 文本超出气泡上限宽度时左右平移的速度与两端停顿。 */
#define BUBBLE_SCROLL_PX_PER_S 45
#define BUBBLE_SCROLL_PAUSE_MS 700

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static size_t utf8_char_len(const char *s) {
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0 && s[1]) return 2;
    if ((c & 0xF0) == 0xE0 && s[1] && s[2]) return 3;
    if ((c & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) return 4;
    return 1;
}

static char *dup_single_line_text(const char *text) {
    if (!text || !text[0]) return NULL;

    char *out = lv_malloc(BUBBLE_TEXT_MAX_BYTES + 1);
    if (!out) return NULL;

    size_t j = 0;
    bool prev_space = false;
    for (size_t i = 0; text[i] && j < BUBBLE_TEXT_MAX_BYTES;) {
        unsigned char c = (unsigned char)text[i];
        if (c == '\r' || c == '\n' || c == '\t') {
            if (!prev_space && j < BUBBLE_TEXT_MAX_BYTES) {
                out[j++] = ' ';
                prev_space = true;
            }
            i++;
            continue;
        }
        if (c < 0x20) {
            i++;
            continue;
        }

        size_t n = utf8_char_len(&text[i]);
        if (j + n > BUBBLE_TEXT_MAX_BYTES) break;
        memcpy(&out[j], &text[i], n);
        j += n;
        i += n;
        prev_space = false;
    }

    while (j > 0 && out[j - 1] == ' ') j--;
    out[j] = '\0';
    return out;
}

typedef struct {
    lv_obj_t *body_shadow;
    lv_obj_t *tail_shadow;
    lv_obj_t *body;
    lv_obj_t *tail;
    lv_obj_t *label;
} bubble_ctx_t;

static void anim_opa_cb(void *var, int32_t v) {
    lv_obj_set_style_opa((lv_obj_t *)var, v, 0);
}

static void anim_label_x_cb(void *var, int32_t v) {
    lv_obj_set_x((lv_obj_t *)var, v);
}

static void on_delete(lv_event_t *e) {
    lv_obj_t *obj = lv_event_get_target_obj(e);
    // 删除挂在该对象上的淡入动画, 避免对象释放后回调访问已释放内存
    lv_anim_delete(obj, anim_opa_cb);
    bubble_ctx_t *ctx = lv_obj_get_user_data(obj);
    if (ctx) {
        if (ctx->label) lv_anim_delete(ctx->label, anim_label_x_cb);
        lv_free(ctx);
    }
}

lv_obj_t *codex_bubble_create(lv_obj_t *parent) {
    if (!parent) parent = lv_screen_active();

    bubble_ctx_t *ctx = lv_malloc_zeroed(sizeof(*ctx));
    if (!ctx) return NULL;

    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_user_data(root, ctx);
    lv_obj_add_event_cb(root, on_delete, LV_EVENT_DELETE, NULL);
    lv_obj_set_size(root, BUBBLE_MIN_BODY_W + BUBBLE_ROOT_EXTRA_W,
                    LV_SIZE_CONTENT);
    lv_obj_align(root, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    ctx->tail_shadow = lv_obj_create(root);
    lv_obj_set_size(ctx->tail_shadow, BUBBLE_TAIL_SIZE, BUBBLE_TAIL_SIZE);
    lv_obj_align(ctx->tail_shadow, LV_ALIGN_TOP_LEFT, 98, 34);
    lv_obj_set_style_bg_color(ctx->tail_shadow, lv_color_hex(0x3B82F6), 0);
    lv_obj_set_style_bg_opa(ctx->tail_shadow, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ctx->tail_shadow, 0, 0);
    lv_obj_set_style_radius(ctx->tail_shadow, 0, 0);
    lv_obj_set_style_transform_rotation(ctx->tail_shadow, 450, 0);
    lv_obj_clear_flag(ctx->tail_shadow, LV_OBJ_FLAG_SCROLLABLE);

    ctx->body_shadow = lv_obj_create(root);
    lv_obj_set_size(ctx->body_shadow, BUBBLE_MIN_BODY_W, LV_SIZE_CONTENT);
    lv_obj_align(ctx->body_shadow, LV_ALIGN_TOP_LEFT, 6, 6);
    lv_obj_set_style_radius(ctx->body_shadow, 18, 0);
    lv_obj_set_style_bg_color(ctx->body_shadow, lv_color_hex(0x3B82F6), 0);
    lv_obj_set_style_bg_opa(ctx->body_shadow, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ctx->body_shadow, 0, 0);
    lv_obj_clear_flag(ctx->body_shadow, LV_OBJ_FLAG_SCROLLABLE);

    ctx->tail = lv_obj_create(root);
    lv_obj_set_size(ctx->tail, BUBBLE_TAIL_SIZE, BUBBLE_TAIL_SIZE);
    lv_obj_align(ctx->tail, LV_ALIGN_TOP_LEFT, 92, 28);
    lv_obj_set_style_bg_color(ctx->tail, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(ctx->tail, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ctx->tail, 2, 0);
    lv_obj_set_style_border_color(ctx->tail, lv_color_hex(0x111111), 0);
    lv_obj_set_style_radius(ctx->tail, 0, 0);
    lv_obj_set_style_transform_rotation(ctx->tail, 450, 0);
    lv_obj_clear_flag(ctx->tail, LV_OBJ_FLAG_SCROLLABLE);

    ctx->body = lv_obj_create(root);
    lv_obj_set_size(ctx->body, BUBBLE_MIN_BODY_W, LV_SIZE_CONTENT);
    lv_obj_align(ctx->body, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_radius(ctx->body, 18, 0);
    lv_obj_set_style_bg_color(ctx->body, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(ctx->body, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ctx->body, 2, 0);
    lv_obj_set_style_border_color(ctx->body, lv_color_hex(0x111111), 0);
    lv_obj_set_style_pad_left(ctx->body, BUBBLE_PAD_X, 0);
    lv_obj_set_style_pad_right(ctx->body, BUBBLE_PAD_X, 0);
    lv_obj_set_style_pad_top(ctx->body, BUBBLE_PAD_Y, 0);
    lv_obj_set_style_pad_bottom(ctx->body, BUBBLE_PAD_Y, 0);
    lv_obj_set_style_clip_corner(ctx->body, true, 0);
    lv_obj_clear_flag(ctx->body, LV_OBJ_FLAG_SCROLLABLE);

    /* 标签宽度始终等于文本宽度(单行, 不换行), 由 resize_bubble 手动定位:
     * 放得下就居中; 超过气泡上限宽度就用动画左右平移。LVGL 自带的
     * SCROLL 模式会先按固定宽度换行(中文逐字可断), 结果是上下滚, 不能用。 */
    ctx->label = lv_label_create(ctx->body);
    lv_obj_set_size(ctx->label, LV_SIZE_CONTENT, BUBBLE_LABEL_H);
    lv_label_set_long_mode(ctx->label, LV_LABEL_LONG_CLIP);
    lv_obj_add_flag(ctx->label, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_label_set_text(ctx->label, "");
    lv_obj_set_style_text_color(ctx->label, lv_color_hex(0x0F172A), 0);

    lv_obj_set_style_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(root, LV_OBJ_FLAG_HIDDEN);

    ESP_LOGI(TAG, "✅ 对话气泡已创建");
    return root;
}

static void resize_bubble(lv_obj_t *bubble, bubble_ctx_t *ctx) {
    /* 气泡随文本拉伸到上限宽度; 文本再长就在可视区内左右平移。 */
    lv_anim_delete(ctx->label, anim_label_x_cb);
    lv_obj_set_size(ctx->label, LV_SIZE_CONTENT, BUBBLE_LABEL_H);
    lv_obj_update_layout(ctx->label);
    int32_t text_w = lv_obj_get_width(ctx->label);

    int32_t max_body_w = BUBBLE_MAX_BODY_W;
    lv_obj_t *parent = lv_obj_get_parent(bubble);
    if (parent) {
        int32_t parent_w = lv_obj_get_width(parent);
        if (parent_w > 0) {
            int32_t parent_max = parent_w - BUBBLE_ROOT_EXTRA_W - 24;
            max_body_w = clamp_i32(parent_max, BUBBLE_MIN_BODY_W,
                                   BUBBLE_MAX_BODY_W);
        }
    }
    int32_t body_w = clamp_i32(text_w + (BUBBLE_PAD_X * 2),
                               BUBBLE_MIN_BODY_W, max_body_w);
    int32_t visible_w = body_w - (BUBBLE_PAD_X * 2);
    int32_t body_h = BUBBLE_BODY_H;
    int32_t label_y = (body_h - (BUBBLE_PAD_Y * 2) - BUBBLE_LABEL_H) / 2;

    if (text_w <= visible_w) {
        lv_obj_set_pos(ctx->label, (visible_w - text_w) / 2, label_y);
    } else {
        int32_t travel = text_w - visible_w;
        uint32_t duration = (uint32_t)travel * 1000u / BUBBLE_SCROLL_PX_PER_S;
        if (duration < 800) duration = 800;
        lv_obj_set_pos(ctx->label, 0, label_y);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, ctx->label);
        lv_anim_set_exec_cb(&a, anim_label_x_cb);
        lv_anim_set_values(&a, 0, -travel);
        lv_anim_set_duration(&a, duration);
        lv_anim_set_playback_duration(&a, duration);
        lv_anim_set_delay(&a, BUBBLE_SCROLL_PAUSE_MS);
        lv_anim_set_playback_delay(&a, BUBBLE_SCROLL_PAUSE_MS);
        lv_anim_set_repeat_delay(&a, BUBBLE_SCROLL_PAUSE_MS);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);
    }

    int32_t root_w = body_w + BUBBLE_ROOT_EXTRA_W;
    lv_obj_set_size(ctx->body, body_w, body_h);
    lv_obj_set_size(ctx->body_shadow, body_w, body_h);
    lv_obj_align(ctx->body_shadow, LV_ALIGN_TOP_LEFT, 6, 6);

    int32_t tail_y = body_h - 8;
    int32_t tail_x = (root_w / 2) + 15;
    lv_obj_align(ctx->tail, LV_ALIGN_TOP_LEFT, tail_x, tail_y);
    lv_obj_align(ctx->tail_shadow, LV_ALIGN_TOP_LEFT, tail_x + 6, tail_y + 6);
    lv_obj_set_size(bubble, root_w, body_h + BUBBLE_TAIL_SIZE);
}

void codex_bubble_show(lv_obj_t *bubble, const char *role, const char *text) {
    if (!bubble || !text) return;
    bubble_ctx_t *ctx = lv_obj_get_user_data(bubble);
    if (!ctx) return;
    bool was_hidden = lv_obj_has_flag(bubble, LV_OBJ_FLAG_HIDDEN);

    lv_color_t text_col = lv_color_hex(0x0F172A);
    if (role && strcmp(role, "user") == 0) {
        text_col = lv_color_hex(0x059669);
    } else if (role && strcmp(role, "system") == 0) {
        text_col = lv_color_hex(0xB45309);
    } else if (role && strcmp(role, "thinking") == 0) {
        text_col = lv_color_hex(0x1D4ED8);
    }

    char *single_line = dup_single_line_text(text);
    if (!single_line) return;

    lv_label_set_text(ctx->label, single_line);
    lv_free(single_line);
    lv_obj_set_style_text_color(ctx->label, text_col, 0);
    lv_obj_set_style_bg_color(ctx->body, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_color(ctx->tail, lv_color_hex(0xFFFFFF), 0);
    lv_obj_remove_flag(bubble, LV_OBJ_FLAG_HIDDEN);
    resize_bubble(bubble, ctx);
    ESP_LOGI(TAG, "✅ 状态气泡已更新");

    lv_anim_delete(bubble, anim_opa_cb);
    if (!was_hidden) {
        lv_obj_set_style_opa(bubble, LV_OPA_COVER, 0);
        return;
    }

    // 首次显示淡入；后续状态替换保持可见, 避免气泡闪烁。
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, bubble);
    lv_anim_set_exec_cb(&a, anim_opa_cb);
    lv_anim_set_values(&a, LV_OPA_TRANSP, LV_OPA_COVER);
    lv_anim_set_duration(&a, 200);
    lv_anim_start(&a);
}

void codex_bubble_hide(lv_obj_t *bubble) {
    if (bubble) {
        lv_obj_add_flag(bubble, LV_OBJ_FLAG_HIDDEN);
        ESP_LOGI(TAG, "✅ 状态气泡隐藏");
    }
}
