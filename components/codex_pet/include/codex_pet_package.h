/* SPDX-License-Identifier: Apache-2.0
 * Codex Pet 动态素材包格式。电脑端与设备端必须保持字段布局一致。
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CODEX_PET_PACKAGE_MAGIC "CPET"
#define CODEX_PET_PACKAGE_VERSION 2
#define CODEX_PET_PACKAGE_HEADER_SIZE 256
#define CODEX_PET_PACKAGE_PIXEL_I8 2
#define CODEX_PET_PACKAGE_I8_PALETTE_SIZE 1024u
#define CODEX_PET_PACKAGE_MAX_FRAMES 128
#define CODEX_PET_PACKAGE_MAX_ANIM_ENTRIES 256
#define CODEX_PET_PACKAGE_STATE_COUNT 9

typedef struct __attribute__((packed)) {
    uint8_t magic[4];
    uint16_t version;
    uint16_t header_size;
    uint32_t total_size;
    uint32_t generation;
    uint16_t width;
    uint16_t height;
    uint16_t frame_count;
    uint16_t anim_entry_count;
    uint16_t state_count;
    uint16_t pixel_format;
    uint32_t state_table_offset;
    uint32_t frame_table_offset;
    uint32_t pixel_data_offset;
    uint32_t pixel_data_size;
    uint32_t payload_crc32;
    uint32_t header_crc32;
    char avatar_id[64];
    uint8_t content_sha256[32];
    uint8_t reserved[108];
} codex_pet_package_header_t;

typedef struct __attribute__((packed)) {
    uint16_t first_entry;
    uint16_t entry_count;
} codex_pet_package_state_t;

typedef struct __attribute__((packed)) {
    uint16_t frame_index;
    uint16_t duration_ms;
} codex_pet_package_frame_t;

_Static_assert(sizeof(codex_pet_package_header_t) == CODEX_PET_PACKAGE_HEADER_SIZE,
               "Codex Pet 素材包头大小错误");
_Static_assert(sizeof(codex_pet_package_state_t) == 4,
               "Codex Pet 状态表大小错误");
_Static_assert(sizeof(codex_pet_package_frame_t) == 4,
               "Codex Pet 帧表大小错误");

#ifdef __cplusplus
}
#endif
