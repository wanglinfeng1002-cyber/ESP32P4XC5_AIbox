/* SPDX-License-Identifier: Apache-2.0
 * Codex 像素宠物 LVGL widget.
 *
 * 单例 widget: 一个 lv_image 按照官方动画表自动切帧, 通过状态切换驱动.
 */
#pragma once

#include "codex_pet_assets.h"
#include "lvgl.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 创建宠物到 parent 下, 居中显示. 必须在 LVGL 锁内调用. */
lv_obj_t *codex_pet_create(lv_obj_t *parent);

/* 切换状态. 立即重启该状态的动画循环. */
void codex_pet_set_state(lv_obj_t *pet, codex_pet_state_t state);

codex_pet_state_t codex_pet_get_state(lv_obj_t *pet);

/* 切换宠物形象. id 与 Codex 客户端保持一致: codex/dewey/fireball/... */
bool codex_pet_set_avatar(lv_obj_t *pet, codex_pet_avatar_t avatar);
bool codex_pet_set_avatar_by_id(lv_obj_t *pet, const char *avatar_id);

/* 重新加载刚提交到 A/B 素材分区的活动形象，并立即切换。必须在 LVGL 锁内调用。 */
bool codex_pet_reload_external(lv_obj_t *pet);

codex_pet_avatar_t codex_pet_get_avatar(lv_obj_t *pet);
const char *codex_pet_avatar_id(codex_pet_avatar_t avatar);
const char *codex_pet_avatar_name(codex_pet_avatar_t avatar);
bool codex_pet_avatar_from_id(const char *avatar_id, codex_pet_avatar_t *out);

#ifdef __cplusplus
}
#endif
