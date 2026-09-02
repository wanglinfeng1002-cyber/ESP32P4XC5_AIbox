/* SPDX-License-Identifier: Apache-2.0
 * Codex 宠物精灵帧表 (生成代码 + widget 共享).
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CODEX_PET_STATE_IDLE = 0,
    CODEX_PET_STATE_RUNNING_RIGHT,
    CODEX_PET_STATE_RUNNING_LEFT,
    CODEX_PET_STATE_WAVING,
    CODEX_PET_STATE_JUMPING,
    CODEX_PET_STATE_FAILED,
    CODEX_PET_STATE_WAITING,
    CODEX_PET_STATE_RUNNING,
    CODEX_PET_STATE_REVIEW,
    CODEX_PET_STATE_COUNT,
} codex_pet_state_t;

typedef enum {
    CODEX_PET_AVATAR_CODEX = 0,
    CODEX_PET_AVATAR_DEWEY,
    CODEX_PET_AVATAR_FIREBALL,
    CODEX_PET_AVATAR_ROCKY,
    CODEX_PET_AVATAR_SEEDY,
    CODEX_PET_AVATAR_STACKY,
    CODEX_PET_AVATAR_BSOD,
    CODEX_PET_AVATAR_NULL_SIGNAL,
    CODEX_PET_AVATAR_COUNT,
} codex_pet_avatar_t;

typedef struct {
    const lv_image_dsc_t *frame;
    uint16_t duration_ms;
} codex_pet_anim_frame_t;

typedef struct {
    const codex_pet_anim_frame_t *frames;
    uint16_t count;
} codex_pet_anim_t;

extern const codex_pet_anim_t pet_codex_anims[CODEX_PET_STATE_COUNT];
extern const codex_pet_anim_t pet_dewey_anims[CODEX_PET_STATE_COUNT];
extern const codex_pet_anim_t pet_fireball_anims[CODEX_PET_STATE_COUNT];
extern const codex_pet_anim_t pet_rocky_anims[CODEX_PET_STATE_COUNT];
extern const codex_pet_anim_t pet_seedy_anims[CODEX_PET_STATE_COUNT];
extern const codex_pet_anim_t pet_stacky_anims[CODEX_PET_STATE_COUNT];
extern const codex_pet_anim_t pet_bsod_anims[CODEX_PET_STATE_COUNT];
extern const codex_pet_anim_t pet_null_signal_anims[CODEX_PET_STATE_COUNT];
extern const lv_image_dsc_t chatgpt_logo_48;
extern const lv_image_dsc_t codex_sound_icon_on_28;
extern const lv_image_dsc_t codex_sound_icon_off_28;
extern const lv_image_dsc_t codex_zap_icon_32;

#ifdef __cplusplus
}
#endif
