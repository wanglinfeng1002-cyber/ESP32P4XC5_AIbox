/* SPDX-License-Identifier: Apache-2.0
 * Codex 提示音: 非阻塞事件音效队列.
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CODEX_SOUND_CONNECT = 0,
    CODEX_SOUND_MESSAGE,
    CODEX_SOUND_WORKING,
    CODEX_SOUND_SUCCESS,
    CODEX_SOUND_ERROR,
    CODEX_SOUND_AVATAR,
    CODEX_SOUND_LOW_QUOTA,
    CODEX_SOUND_COUNT,
} codex_sound_id_t;

esp_err_t codex_sound_start(void);
void codex_sound_play(codex_sound_id_t sound);
void codex_sound_set_enabled(bool enabled);
bool codex_sound_is_enabled(void);
bool codex_sound_toggle_enabled(void);

#ifdef __cplusplus
}
#endif
