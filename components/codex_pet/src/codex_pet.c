/* SPDX-License-Identifier: Apache-2.0 */

#include "codex_pet.h"
#include "codex_pet_package.h"
#include "codex_pet_storage.h"

#include "esp_heap_caps.h"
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
    bool external;
    uint16_t frame_idx;
    lv_timer_t *timer;
} pet_ctx_t;

typedef struct {
    bool valid;
    char avatar_id[64];
    uint8_t *package_data;
    lv_image_dsc_t frames[CODEX_PET_PACKAGE_MAX_FRAMES];
    codex_pet_anim_frame_t anim_entries[CODEX_PET_PACKAGE_MAX_ANIM_ENTRIES];
    codex_pet_anim_t anims[CODEX_PET_STATE_COUNT];
} external_pet_t;

static external_pet_t s_external;
_Static_assert(CODEX_PET_STATE_COUNT == CODEX_PET_PACKAGE_STATE_COUNT,
               "动画状态与素材协议数量必须一致");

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
    if (ctx && ctx->external && s_external.valid) return s_external.anims;
    return avatar_def(ctx ? ctx->avatar : CODEX_PET_AVATAR_CODEX)->anims;
}

static bool load_external_asset(void) {
    const uint8_t *mapped = codex_pet_storage_active_data();
    const codex_pet_package_header_t *stored_header =
        codex_pet_storage_active_header();
    if (!mapped || !stored_header ||
        stored_header->state_count != CODEX_PET_STATE_COUNT ||
        stored_header->frame_count > CODEX_PET_PACKAGE_MAX_FRAMES ||
        stored_header->anim_entry_count > CODEX_PET_PACKAGE_MAX_ANIM_ENTRIES) {
        codex_pet_storage_release_mapping();
        return false;
    }
    /* 包头由存储模块保存，像素映射稍后会立即解除。这里取值副本，禁止在
     * esp_partition_munmap() 之后继续解引用 mmap 地址。 */
    codex_pet_package_header_t header = *stored_header;

    uint8_t *base = heap_caps_malloc(header.total_size,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!base) {
        ESP_LOGE(TAG, "❌ 动态宠物 PSRAM 分配失败：size=%u",
                 (unsigned)header.total_size);
        codex_pet_storage_release_mapping();
        return false;
    }
    memcpy(base, mapped, header.total_size);
    codex_pet_storage_release_mapping();

    const codex_pet_package_state_t *states =
        (const codex_pet_package_state_t *)(base + header.state_table_offset);
    const codex_pet_package_frame_t *entries =
        (const codex_pet_package_frame_t *)(base + header.frame_table_offset);

    /* 在覆盖当前描述符前校验全部索引。这样即使新包异常，旧形象仍可继续
     * 工作；存储层的 CRC 校验负责字节完整性，这里负责动画语义完整性。 */
    for (uint16_t i = 0; i < header.anim_entry_count; ++i) {
        if (entries[i].frame_index >= header.frame_count ||
            entries[i].duration_ms == 0) {
            ESP_LOGE(TAG, "❌ 动态宠物帧表无效：entry=%u frame=%u duration=%u",
                     (unsigned)i, (unsigned)entries[i].frame_index,
                     (unsigned)entries[i].duration_ms);
            heap_caps_free(base);
            return false;
        }
    }
    for (uint16_t state = 0; state < CODEX_PET_STATE_COUNT; ++state) {
        uint32_t end = (uint32_t)states[state].first_entry +
                       states[state].entry_count;
        if (states[state].entry_count == 0 || end > header.anim_entry_count) {
            ESP_LOGE(TAG, "❌ 动态宠物状态表无效：state=%u", (unsigned)state);
            heap_caps_free(base);
            return false;
        }
    }

    memset(&s_external, 0, sizeof(s_external));
    external_pet_t *next = &s_external;
    next->package_data = base;
    memcpy(next->avatar_id, header.avatar_id, sizeof(next->avatar_id));
    size_t frame_bytes = CODEX_PET_PACKAGE_I8_PALETTE_SIZE +
                         (size_t)header.width * header.height;

    for (uint16_t i = 0; i < header.frame_count; ++i) {
        lv_image_dsc_t *frame = &next->frames[i];
        frame->header.cf = LV_COLOR_FORMAT_I8;
        frame->header.w = header.width;
        frame->header.h = header.height;
        frame->header.stride = header.width;
        frame->data_size = frame_bytes;
        frame->data = base + header.pixel_data_offset + frame_bytes * i;
    }

    for (uint16_t i = 0; i < header.anim_entry_count; ++i) {
        next->anim_entries[i].frame = &next->frames[entries[i].frame_index];
        next->anim_entries[i].duration_ms = entries[i].duration_ms;
    }

    for (uint16_t state = 0; state < CODEX_PET_STATE_COUNT; ++state) {
        next->anims[state].frames =
            &next->anim_entries[states[state].first_entry];
        next->anims[state].count = states[state].entry_count;
    }
    next->valid = true;
    ESP_LOGI(TAG,
             "✅ 动态宠物素材已加载：avatar=%s frames=%u size=%ux%u format=I8",
             s_external.avatar_id, (unsigned)header.frame_count,
             (unsigned)header.width, (unsigned)header.height);
    return true;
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
    if (codex_pet_storage_init() == ESP_OK && load_external_asset()) {
        ctx->external = true;
        codex_pet_avatar_from_id(s_external.avatar_id, &ctx->avatar);
    }
    ctx->frame_idx = 0;

    lv_obj_t *img = lv_image_create(parent);
    lv_obj_set_user_data(img, ctx);
    lv_obj_add_event_cb(img, on_delete, LV_EVENT_DELETE, NULL);

    /* 像素艺术: 关闭抗锯齿 */
    lv_image_set_antialias(img, false);

    schedule_next_frame(img, ctx);
    const lv_image_dsc_t *first_frame =
        current_anims(ctx)[CODEX_PET_STATE_IDLE].frames[0].frame;
    ESP_LOGI(TAG, "✅ 宠物精灵已创建 avatar=%s frames=%d size=%ux%u format=I8",
             ctx->external ? s_external.avatar_id : codex_pet_avatar_id(ctx->avatar),
             current_anims(ctx)[CODEX_PET_STATE_IDLE].count,
             (unsigned)first_frame->header.w, (unsigned)first_frame->header.h);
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
    if (!ctx->external && ctx->avatar == avatar) return true;

    ctx->external = false;
    ctx->avatar = avatar;
    ctx->frame_idx = 0;
    schedule_next_frame(pet, ctx);
    ESP_LOGI(TAG, "✅ 宠物形象已切换: %s", codex_pet_avatar_id(avatar));
    return true;
}

bool codex_pet_set_avatar_by_id(lv_obj_t *pet, const char *avatar_id) {
    if (!pet || !avatar_id || !avatar_id[0]) return false;
    pet_ctx_t *ctx = lv_obj_get_user_data(pet);
    if (!ctx) return false;
    if (s_external.valid && strcmp(avatar_id, s_external.avatar_id) == 0) {
        ctx->external = true;
        codex_pet_avatar_from_id(avatar_id, &ctx->avatar);
        ctx->frame_idx = 0;
        schedule_next_frame(pet, ctx);
        ESP_LOGI(TAG, "✅ 已切换到分区宠物形象：%s", avatar_id);
        return true;
    }
    codex_pet_avatar_t avatar = CODEX_PET_AVATAR_CODEX;
    if (!codex_pet_avatar_from_id(avatar_id, &avatar)) return false;
    return codex_pet_set_avatar(pet, avatar);
}

bool codex_pet_reload_external(lv_obj_t *pet) {
    if (!pet) return false;
    pet_ctx_t *ctx = lv_obj_get_user_data(pet);
    if (!ctx) return false;
    uint8_t *old_package = s_external.package_data;
    if (!load_external_asset()) return false;
    ctx->external = true;
    codex_pet_avatar_from_id(s_external.avatar_id, &ctx->avatar);
    ctx->frame_idx = 0;
    schedule_next_frame(pet, ctx);
    if (old_package) heap_caps_free(old_package);
    ESP_LOGI(TAG, "✅ 分区宠物形象已热切换：%s", s_external.avatar_id);
    return true;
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
