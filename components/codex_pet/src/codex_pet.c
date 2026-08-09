/* SPDX-License-Identifier: Apache-2.0 */

#include "codex_pet.h"

#include "esp_log.h"
#include "lvgl.h"
#include <string.h>

static const char *TAG = "codex_pet";

typedef struct {
    codex_pet_avatar_t avatar;
    const char *id;
    const char *name;
    const codex_pet_anim_t *anims;
} pet_avatar_def_t;

typedef struct {
    codex_pet_state_t state;
    codex_pet_avatar_t avatar;
    uint16_t frame_idx;
    lv_timer_t *timer;
} pet_ctx_t;

static const pet_avatar_def_t PET_AVATARS[] = {
    {CODEX_PET_AVATAR_CODEX, "codex", "Codex", pet_codex_anims},
    {CODEX_PET_AVATAR_DEWEY, "dewey", "Dewey", pet_dewey_anims},
    {CODEX_PET_AVATAR_FIREBALL, "fireball", "Fireball", pet_fireball_anims},
    {CODEX_PET_AVATAR_ROCKY, "rocky", "Rocky", pet_rocky_anims},
    {CODEX_PET_AVATAR_SEEDY, "seedy", "Seedy", pet_seedy_anims},
    {CODEX_PET_AVATAR_STACKY, "stacky", "Stacky", pet_stacky_anims},
    {CODEX_PET_AVATAR_BSOD, "bsod", "BSOD", pet_bsod_anims},
    {CODEX_PET_AVATAR_NULL_SIGNAL, "null-signal", "Null Signal",
     pet_null_signal_anims},
};

static const pet_avatar_def_t *avatar_def(codex_pet_avatar_t avatar) {
    for (size_t i = 0; i < sizeof(PET_AVATARS) / sizeof(PET_AVATARS[0]); ++i) {
        if (PET_AVATARS[i].avatar == avatar) return &PET_AVATARS[i];
    }
    return &PET_AVATARS[0];
}

static const codex_pet_anim_t *current_anims(const pet_ctx_t *ctx) {
    return avatar_def(ctx ? ctx->avatar : CODEX_PET_AVATAR_CODEX)->anims;
}

static void schedule_next_frame(lv_obj_t *img, pet_ctx_t *ctx);

static void on_timer(lv_timer_t *t) {
    lv_obj_t *img = lv_timer_get_user_data(t);
    pet_ctx_t *ctx = lv_obj_get_user_data(img);
    if (!ctx) return;  // image 被外部 clean user_data 时防御性退出
    const codex_pet_anim_t *anim = &current_anims(ctx)[ctx->state];
    if (anim->count == 0) return;

    ctx->frame_idx = (ctx->frame_idx + 1) % anim->count;
    lv_image_set_src(img, anim->frames[ctx->frame_idx].frame);

    /* 下一帧时长可能不同, 重置周期 */
    lv_timer_set_period(t, anim->frames[ctx->frame_idx].duration_ms);
}

static void schedule_next_frame(lv_obj_t *img, pet_ctx_t *ctx) {
    const codex_pet_anim_t *anim = &current_anims(ctx)[ctx->state];
    if (anim->count == 0) return;
    if (ctx->frame_idx >= anim->count) ctx->frame_idx = 0;
    lv_image_set_src(img, anim->frames[ctx->frame_idx].frame);
    if (ctx->timer) {
        lv_timer_set_period(ctx->timer, anim->frames[ctx->frame_idx].duration_ms);
        lv_timer_reset(ctx->timer);
    } else {
        ctx->timer = lv_timer_create(
            on_timer, anim->frames[ctx->frame_idx].duration_ms, img);
    }
}

static void on_delete(lv_event_t *e) {
    lv_obj_t *img = lv_event_get_target_obj(e);
    pet_ctx_t *ctx = lv_obj_get_user_data(img);
    if (!ctx) return;
    if (ctx->timer) lv_timer_delete(ctx->timer);
    lv_free(ctx);
}

lv_obj_t *codex_pet_create(lv_obj_t *parent) {
    if (!parent) parent = lv_screen_active();

    pet_ctx_t *ctx = lv_malloc_zeroed(sizeof(*ctx));
    if (!ctx) {
        ESP_LOGE(TAG, "❌ 宠物上下文内存分配失败");
        return NULL;
    }
    ctx->state = CODEX_PET_STATE_IDLE;
    ctx->avatar = CODEX_PET_AVATAR_CODEX;
    ctx->frame_idx = 0;

    lv_obj_t *img = lv_image_create(parent);
    lv_obj_set_user_data(img, ctx);
    lv_obj_add_event_cb(img, on_delete, LV_EVENT_DELETE, NULL);

    /* 像素艺术: 关闭抗锯齿 */
    lv_image_set_antialias(img, false);

    schedule_next_frame(img, ctx);
    ESP_LOGI(TAG, "✅ 宠物精灵已创建 avatar=%s frames=%d",
             codex_pet_avatar_id(ctx->avatar),
             current_anims(ctx)[CODEX_PET_STATE_IDLE].count);
    return img;
}

void codex_pet_set_state(lv_obj_t *pet, codex_pet_state_t state) {
    if (!pet || state >= CODEX_PET_STATE_COUNT) return;
    pet_ctx_t *ctx = lv_obj_get_user_data(pet);
    if (!ctx || ctx->state == state) return;
    ctx->state = state;
    ctx->frame_idx = 0;
    schedule_next_frame(pet, ctx);
}

codex_pet_state_t codex_pet_get_state(lv_obj_t *pet) {
    if (!pet) return CODEX_PET_STATE_IDLE;
    pet_ctx_t *ctx = lv_obj_get_user_data(pet);
    return ctx ? ctx->state : CODEX_PET_STATE_IDLE;
}

bool codex_pet_set_avatar(lv_obj_t *pet, codex_pet_avatar_t avatar) {
    if (!pet || avatar >= CODEX_PET_AVATAR_COUNT) return false;
    pet_ctx_t *ctx = lv_obj_get_user_data(pet);
    if (!ctx) return false;
    if (ctx->avatar == avatar) return true;

    ctx->avatar = avatar;
    ctx->frame_idx = 0;
    schedule_next_frame(pet, ctx);
    ESP_LOGI(TAG, "✅ 宠物形象已切换: %s", codex_pet_avatar_id(avatar));
    return true;
}

bool codex_pet_set_avatar_by_id(lv_obj_t *pet, const char *avatar_id) {
    codex_pet_avatar_t avatar = CODEX_PET_AVATAR_CODEX;
    if (!codex_pet_avatar_from_id(avatar_id, &avatar)) return false;
    return codex_pet_set_avatar(pet, avatar);
}

codex_pet_avatar_t codex_pet_get_avatar(lv_obj_t *pet) {
    if (!pet) return CODEX_PET_AVATAR_CODEX;
    pet_ctx_t *ctx = lv_obj_get_user_data(pet);
    return ctx ? ctx->avatar : CODEX_PET_AVATAR_CODEX;
}

const char *codex_pet_avatar_id(codex_pet_avatar_t avatar) {
    return avatar_def(avatar)->id;
}

const char *codex_pet_avatar_name(codex_pet_avatar_t avatar) {
    return avatar_def(avatar)->name;
}

bool codex_pet_avatar_from_id(const char *avatar_id, codex_pet_avatar_t *out) {
    if (!avatar_id || !avatar_id[0]) return false;
    for (size_t i = 0; i < sizeof(PET_AVATARS) / sizeof(PET_AVATARS[0]); ++i) {
        if (strcmp(avatar_id, PET_AVATARS[i].id) == 0) {
            if (out) *out = PET_AVATARS[i].avatar;
            return true;
        }
    }
    return false;
}
