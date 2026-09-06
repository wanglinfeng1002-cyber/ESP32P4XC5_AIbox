/* SPDX-License-Identifier: Apache-2.0
 * Codex Pet 动态素材 A/B 分区存储。
 */
#pragma once

#include "codex_pet_package.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool available;
    size_t size;
    uint32_t generation;
    char avatar_id[64];
    char sha256[65];
} codex_pet_storage_slot_status_t;

typedef struct {
    bool available;
    bool receiving;
    int active_slot;
    size_t active_size;
    size_t received_size;
    size_t expected_size;
    char avatar_id[64];
    char sha256[65];
    codex_pet_storage_slot_status_t slots[2];
} codex_pet_storage_status_t;

/* 初始化并校验两个槽，选择 generation 最大的有效素材。可重复调用。 */
esp_err_t codex_pet_storage_init(void);

/* 开始写入非活动槽。素材包头暂存在 RAM，提交时最后写入 Flash。 */
esp_err_t codex_pet_storage_begin(size_t total_size, const char *avatar_id,
                                  const char *sha256_hex);

/* 顺序接收素材包原始字节。USB CDC 可按任意块大小调用。 */
esp_err_t codex_pet_storage_write(const uint8_t *data, size_t size);

/* 数据收完并通过校验后提交新槽；提交成功后 active_data 指向新包。 */
esp_err_t codex_pet_storage_commit(void);

/* 激活已存在且 ID/SHA-256 完全匹配的非活动槽，仅原子更新首扇区。 */
esp_err_t codex_pet_storage_activate(int slot, const char *avatar_id,
                                     const char *sha256_hex);

void codex_pet_storage_abort(void);
bool codex_pet_storage_is_receiving(void);
size_t codex_pet_storage_remaining(void);
void codex_pet_storage_get_status(codex_pet_storage_status_t *out);

const uint8_t *codex_pet_storage_active_data(void);
const codex_pet_package_header_t *codex_pet_storage_active_header(void);

/* 素材复制到 PSRAM 后释放活动槽 mmap，擦写期间不得保留 Flash 映射。 */
void codex_pet_storage_release_mapping(void);
esp_err_t codex_pet_storage_map_active(void);
void codex_pet_storage_restore_active(int slot);

#ifdef __cplusplus
}
#endif
