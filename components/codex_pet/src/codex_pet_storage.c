/* SPDX-License-Identifier: Apache-2.0 */

#include "codex_pet_storage.h"

#include "esp_log.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "pet_storage";

#define PET_PARTITION_LABEL "pet_assets"
#define PET_SLOT_COUNT 2
#define PET_FLASH_BLOCK 4096u
#define PET_FLASH_ERASE_BLOCK 0x10000u
#define PET_SLOT_ALIGNMENT 0x10000u
#define PET_SLOT_MIN_SIZE 0x100000u

typedef struct {
    bool valid;
    codex_pet_package_header_t header;
} slot_info_t;

typedef struct {
    bool active;
    bool failed;
    int target_slot;
    size_t expected_size;
    size_t received_size;
    uint32_t payload_crc;
    char expected_avatar_id[64];
    uint8_t expected_sha256[32];
    codex_pet_package_header_t header;
} transfer_t;

static const esp_partition_t *s_partition;
static size_t s_slot_size;
static bool s_initialized;
static slot_info_t s_slots[PET_SLOT_COUNT];
static int s_active_slot = -1;
static const uint8_t *s_active_data;
static esp_partition_mmap_handle_t s_active_map;
static transfer_t s_transfer;

static uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t size) {
    // IDF 5.5.4 ROM API 自带首尾取反，保持既有流式 CRC 的内部状态约定。
    return ~esp_rom_crc32_le(~crc, data, size);
}

static uint32_t crc32_bytes(const uint8_t *data, size_t size) {
    return crc32_update(0xFFFFFFFFu, data, size) ^ 0xFFFFFFFFu;
}

static bool parse_sha256(const char *hex, uint8_t out[32]) {
    if (!hex || strlen(hex) != 64) return false;
    for (size_t i = 0; i < 32; ++i) {
        unsigned value = 0;
        for (size_t j = 0; j < 2; ++j) {
            char c = hex[i * 2 + j];
            unsigned digit;
            if (c >= '0' && c <= '9') digit = c - '0';
            else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
            else return false;
            value = value * 16 + digit;
        }
        out[i] = (uint8_t)value;
    }
    return true;
}

static void format_sha256(const uint8_t sha[32], char out[65]) {
    static const char HEX[] = "0123456789abcdef";
    for (size_t i = 0; i < 32; ++i) {
        out[i * 2] = HEX[sha[i] >> 4];
        out[i * 2 + 1] = HEX[sha[i] & 0x0F];
    }
    out[64] = '\0';
}

static size_t slot_offset(int slot) {
    return (size_t)slot * s_slot_size;
}

static bool header_crc_valid(const codex_pet_package_header_t *header) {
    codex_pet_package_header_t copy = *header;
    uint32_t expected = copy.header_crc32;
    copy.header_crc32 = 0;
    return crc32_bytes((const uint8_t *)&copy, sizeof(copy)) == expected;
}

static bool header_layout_valid(const codex_pet_package_header_t *header) {
    if (memcmp(header->magic, CODEX_PET_PACKAGE_MAGIC, 4) != 0 ||
        header->version != CODEX_PET_PACKAGE_VERSION ||
        header->header_size != CODEX_PET_PACKAGE_HEADER_SIZE ||
        header->total_size < CODEX_PET_PACKAGE_HEADER_SIZE ||
        header->total_size > s_slot_size ||
        header->width == 0 || header->height == 0 ||
        header->frame_count == 0 ||
        header->frame_count > CODEX_PET_PACKAGE_MAX_FRAMES ||
        header->anim_entry_count == 0 ||
        header->anim_entry_count > CODEX_PET_PACKAGE_MAX_ANIM_ENTRIES ||
        header->state_count != CODEX_PET_PACKAGE_STATE_COUNT ||
        header->pixel_format != CODEX_PET_PACKAGE_PIXEL_I8 ||
        header->avatar_id[0] == '\0' ||
        header->avatar_id[sizeof(header->avatar_id) - 1] != '\0') {
        return false;
    }

    uint64_t state_end = (uint64_t)header->state_table_offset +
                         (uint64_t)header->state_count * sizeof(codex_pet_package_state_t);
    uint64_t frame_end = (uint64_t)header->frame_table_offset +
                         (uint64_t)header->anim_entry_count * sizeof(codex_pet_package_frame_t);
    uint64_t pixel_end = (uint64_t)header->pixel_data_offset + header->pixel_data_size;
    uint64_t frame_bytes = CODEX_PET_PACKAGE_I8_PALETTE_SIZE +
                           (uint64_t)header->width * header->height;
    uint64_t expected_pixels = frame_bytes * header->frame_count;
    return header->state_table_offset >= header->header_size &&
           header->frame_table_offset >= state_end &&
           header->pixel_data_offset >= frame_end &&
           pixel_end == header->total_size &&
           header->pixel_data_size == expected_pixels;
}

static bool verify_payload_crc(int slot,
                               const codex_pet_package_header_t *header) {
    uint8_t *buffer = malloc(PET_FLASH_BLOCK);
    if (!buffer) return false;

    uint32_t crc = 0xFFFFFFFFu;
    size_t offset = header->header_size;
    size_t remaining = header->total_size - header->header_size;
    while (remaining > 0) {
        size_t chunk = remaining < PET_FLASH_BLOCK ? remaining : PET_FLASH_BLOCK;
        if (esp_partition_read(s_partition, slot_offset(slot) + offset,
                               buffer, chunk) != ESP_OK) {
            free(buffer);
            return false;
        }
        crc = crc32_update(crc, buffer, chunk);
        offset += chunk;
        remaining -= chunk;
    }
    free(buffer);
    return (crc ^ 0xFFFFFFFFu) == header->payload_crc32;
}

static bool animation_valid(int slot, const codex_pet_package_header_t *header) {
    codex_pet_package_state_t states[CODEX_PET_PACKAGE_STATE_COUNT];
    codex_pet_package_frame_t entries[CODEX_PET_PACKAGE_MAX_ANIM_ENTRIES];
    if (esp_partition_read(s_partition, slot_offset(slot) + header->state_table_offset,
                           states, sizeof(states)) != ESP_OK ||
        esp_partition_read(s_partition, slot_offset(slot) + header->frame_table_offset,
                           entries, header->anim_entry_count * sizeof(entries[0])) != ESP_OK) return false;
    for (unsigned i = 0; i < header->anim_entry_count; ++i) {
        if (entries[i].frame_index >= header->frame_count || entries[i].duration_ms == 0) return false;
    }
    for (unsigned i = 0; i < CODEX_PET_PACKAGE_STATE_COUNT; ++i) {
        if (states[i].entry_count == 0 ||
            (uint32_t)states[i].first_entry + states[i].entry_count > header->anim_entry_count) return false;
    }
    return true;
}

static bool scan_slot(int slot, slot_info_t *info) {
    memset(info, 0, sizeof(*info));
    if (esp_partition_read(s_partition, slot_offset(slot), &info->header,
                           sizeof(info->header)) != ESP_OK) {
        return false;
    }
    if (!header_layout_valid(&info->header) || !header_crc_valid(&info->header)) {
        return false;
    }
    if (!verify_payload_crc(slot, &info->header) || !animation_valid(slot, &info->header)) {
        ESP_LOGW(TAG, "⚠️ 宠物素材槽 %c 载荷 CRC 校验失败", 'A' + slot);
        return false;
    }
    info->valid = true;
    return true;
}

static esp_err_t map_active_slot(int slot) {
    const void *mapped = NULL;
    esp_partition_mmap_handle_t handle = 0;
    esp_err_t ret = esp_partition_mmap(s_partition, slot_offset(slot),
                                       s_slots[slot].header.total_size,
                                       ESP_PARTITION_MMAP_DATA, &mapped, &handle);
    if (ret != ESP_OK) return ret;

    if (s_active_map) {
        esp_partition_munmap(s_active_map);
        s_active_map = 0;
    }
    s_active_map = handle;
    s_active_data = mapped;
    s_active_slot = slot;
    return ESP_OK;
}

esp_err_t codex_pet_storage_init(void) {
    if (s_initialized) return ESP_OK;
    s_partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40,
                                           PET_PARTITION_LABEL);
    if (!s_partition || s_partition->size <
                            PET_SLOT_MIN_SIZE * PET_SLOT_COUNT + PET_SLOT_ALIGNMENT) {
        ESP_LOGE(TAG, "❌ 未找到有效的宠物素材分区");
        return ESP_ERR_NOT_FOUND;
    }
    s_slot_size = ((s_partition->size - PET_SLOT_ALIGNMENT) / PET_SLOT_COUNT) &
                  ~(PET_SLOT_ALIGNMENT - 1u);

    int best = -1;
    for (int slot = 0; slot < PET_SLOT_COUNT; ++slot) {
        if (scan_slot(slot, &s_slots[slot]) &&
            (best < 0 || s_slots[slot].header.generation >
                             s_slots[best].header.generation)) {
            best = slot;
        }
    }
    if (best >= 0) {
        esp_err_t ret = map_active_slot(best);
        if (ret != ESP_OK) return ret;
        ESP_LOGI(TAG, "✅ 已加载宠物素材槽 %c：%s generation=%u",
                 'A' + best, s_slots[best].header.avatar_id,
                 (unsigned)s_slots[best].header.generation);
    } else {
        ESP_LOGI(TAG, "💾 宠物素材分区为空，使用固件内置形象");
    }
    s_initialized = true;
    return ESP_OK;
}

esp_err_t codex_pet_storage_begin(size_t total_size, const char *avatar_id,
                                  const char *sha256_hex) {
    esp_err_t ret = codex_pet_storage_init();
    if (ret != ESP_OK) return ret;
    if (s_transfer.active) return ESP_ERR_INVALID_STATE;
    /* 上一次提交后，LVGL 必须先把新素材复制到 PSRAM 并解除 mmap，才能
     * 擦写另一个槽。否则 ESP32-P4 在 Flash 映射仍有效时擦除同分区，可能
     * 触发总线阻塞或 HP WDT。 */
    if (s_active_map) return ESP_ERR_INVALID_STATE;
    if (total_size < CODEX_PET_PACKAGE_HEADER_SIZE || total_size > s_slot_size ||
        !avatar_id || !avatar_id[0] || strlen(avatar_id) >= 64) {
        return ESP_ERR_INVALID_ARG;
    }

    transfer_t next = {0};
    next.target_slot = s_active_slot == 0 ? 1 : 0;
    next.expected_size = total_size;
    next.payload_crc = 0xFFFFFFFFu;
    memcpy(next.expected_avatar_id, avatar_id, strlen(avatar_id) + 1);
    if (!parse_sha256(sha256_hex, next.expected_sha256)) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t erase_size = (total_size + PET_FLASH_BLOCK - 1) & ~(PET_FLASH_BLOCK - 1);
    // 擦除一开始，缓存中的旧槽信息就不可再用于状态报告和复用。
    s_slots[next.target_slot].valid = false;
    /* 素材已复制到 PSRAM且不再持有 Flash mmap，可使用 64 KiB Block Erase
     * 加速；不足 64 KiB 的尾部仍按 4 KiB 扇区处理。每个擦除命令后主动
     * 让出调度，避免 USB/LVGL 在长擦除期间饥饿。 */
    for (size_t offset = 0; offset < erase_size;) {
        size_t remaining = erase_size - offset;
        size_t chunk = remaining >= PET_FLASH_ERASE_BLOCK
                           ? PET_FLASH_ERASE_BLOCK
                           : PET_FLASH_BLOCK;
        ret = esp_partition_erase_range(
            s_partition, slot_offset(next.target_slot) + offset,
            chunk);
        if (ret != ESP_OK) return ret;
        offset += chunk;
        vTaskDelay(1);
    }

    next.active = true;
    s_transfer = next;
    ESP_LOGI(TAG, "💾 开始接收宠物素材：slot=%c avatar=%s size=%u",
             'A' + s_transfer.target_slot, avatar_id, (unsigned)total_size);
    return ESP_OK;
}

esp_err_t codex_pet_storage_write(const uint8_t *data, size_t size) {
    if (!s_transfer.active || !data || size == 0 ||
        size > s_transfer.expected_size - s_transfer.received_size) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t stream_offset = s_transfer.received_size;
    size_t consumed = 0;
    if (stream_offset < sizeof(s_transfer.header)) {
        size_t header_remaining = sizeof(s_transfer.header) - stream_offset;
        size_t copy_size = size < header_remaining ? size : header_remaining;
        memcpy((uint8_t *)&s_transfer.header + stream_offset, data, copy_size);
        stream_offset += copy_size;
        consumed += copy_size;
    }

    if (consumed < size) {
        size_t payload_size = size - consumed;
        esp_err_t ret = esp_partition_write(
            s_partition, slot_offset(s_transfer.target_slot) + stream_offset,
            data + consumed, payload_size);
        if (ret != ESP_OK) {
            s_transfer.failed = true;
            return ret;
        }
        s_transfer.payload_crc = crc32_update(s_transfer.payload_crc,
                                              data + consumed, payload_size);
    }
    s_transfer.received_size += size;
    return ESP_OK;
}

esp_err_t codex_pet_storage_commit(void) {
    if (!s_transfer.active || s_transfer.failed ||
        s_transfer.received_size != s_transfer.expected_size) {
        return ESP_ERR_INVALID_STATE;
    }
    codex_pet_package_header_t *header = &s_transfer.header;
    if (!header_layout_valid(header) || !header_crc_valid(header) ||
        header->total_size != s_transfer.expected_size ||
        strcmp(header->avatar_id, s_transfer.expected_avatar_id) != 0 ||
        memcmp(header->content_sha256, s_transfer.expected_sha256, 32) != 0 ||
        (s_transfer.payload_crc ^ 0xFFFFFFFFu) != header->payload_crc32 ||
        !animation_valid(s_transfer.target_slot, header)) {
        ESP_LOGE(TAG, "❌ 宠物素材完整性校验失败");
        return ESP_ERR_INVALID_CRC;
    }

    uint32_t generation = 1;
    if (s_active_slot >= 0) {
        generation = s_slots[s_active_slot].header.generation + 1;
        if (generation == 0) generation = 1;
    }
    header->generation = generation;
    header->header_crc32 = 0;
    header->header_crc32 = crc32_bytes((const uint8_t *)header, sizeof(*header));

    esp_err_t ret = esp_partition_write(s_partition,
                                        slot_offset(s_transfer.target_slot),
                                        header, sizeof(*header));
    if (ret != ESP_OK) return ret;

    int target = s_transfer.target_slot;
    char committed_avatar[64];
    memcpy(committed_avatar, header->avatar_id, sizeof(committed_avatar));
    s_slots[target].header = *header;
    s_slots[target].valid = true;
    ret = map_active_slot(target);
    if (ret != ESP_OK) return ret;

    memset(&s_transfer, 0, sizeof(s_transfer));
    ESP_LOGI(TAG, "✅ 宠物素材提交成功：slot=%c avatar=%s generation=%u",
             'A' + target, committed_avatar, (unsigned)generation);
    return ESP_OK;
}

esp_err_t codex_pet_storage_activate(int slot, const char *avatar_id,
                                     const char *sha256_hex) {
    esp_err_t ret = codex_pet_storage_init();
    if (ret != ESP_OK) return ret;
    if (s_transfer.active || s_active_map) return ESP_ERR_INVALID_STATE;
    if (slot < 0 || slot >= PET_SLOT_COUNT || slot == s_active_slot ||
        !s_slots[slot].valid || !avatar_id || !sha256_hex) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t expected_sha256[32];
    slot_info_t checked;
    if (!scan_slot(slot, &checked)) {
        s_slots[slot].valid = false;
        return ESP_ERR_INVALID_CRC;
    }
    s_slots[slot] = checked;
    const codex_pet_package_header_t *slot_header = &s_slots[slot].header;
    if (!parse_sha256(sha256_hex, expected_sha256) ||
        strcmp(slot_header->avatar_id, avatar_id) != 0 ||
        memcmp(slot_header->content_sha256, expected_sha256, 32) != 0) {
        return ESP_ERR_NOT_FOUND;
    }

    uint8_t *sector = malloc(PET_FLASH_BLOCK);
    if (!sector) return ESP_ERR_NO_MEM;
    ret = esp_partition_read(s_partition, slot_offset(slot), sector,
                             PET_FLASH_BLOCK);
    if (ret != ESP_OK) {
        free(sector);
        return ret;
    }

    codex_pet_package_header_t *header =
        (codex_pet_package_header_t *)sector;
    uint32_t generation = s_active_slot >= 0
                              ? s_slots[s_active_slot].header.generation + 1
                              : slot_header->generation + 1;
    if (generation == 0) generation = 1;
    header->generation = generation;
    header->header_crc32 = 0;
    header->header_crc32 = crc32_bytes((const uint8_t *)header,
                                       sizeof(*header));

    /* 首扇区同时包含包头和少量载荷，必须整扇区读改写。断电时旧活动槽
     * 仍然完整，目标槽只有在整个扇区重新写入后才会恢复为有效包。 */
    s_slots[slot].valid = false;
    ret = esp_partition_erase_range(s_partition, slot_offset(slot),
                                    PET_FLASH_BLOCK);
    if (ret == ESP_OK) {
        ret = esp_partition_write(s_partition, slot_offset(slot), sector,
                                  PET_FLASH_BLOCK);
    }
    if (ret != ESP_OK) {
        free(sector);
        return ret;
    }

    s_slots[slot].header = *header;
    s_slots[slot].valid = true;
    free(sector);
    ret = map_active_slot(slot);
    if (ret != ESP_OK) return ret;
    ESP_LOGI(TAG, "✅ 已复用宠物素材槽 %c：avatar=%s generation=%u",
             'A' + slot, avatar_id, (unsigned)generation);
    return ESP_OK;
}

void codex_pet_storage_abort(void) {
    if (s_transfer.active) {
        ESP_LOGW(TAG, "⚠️ 已中止未完成的宠物素材传输");
    }
    memset(&s_transfer, 0, sizeof(s_transfer));
}

bool codex_pet_storage_is_receiving(void) {
    return s_transfer.active;
}

size_t codex_pet_storage_remaining(void) {
    return s_transfer.active
               ? s_transfer.expected_size - s_transfer.received_size
               : 0;
}

void codex_pet_storage_get_status(codex_pet_storage_status_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->active_slot = s_active_slot;
    out->receiving = s_transfer.active;
    out->received_size = s_transfer.received_size;
    out->expected_size = s_transfer.expected_size;
    if (s_active_slot >= 0 && s_slots[s_active_slot].valid) {
        const codex_pet_package_header_t *header = &s_slots[s_active_slot].header;
        out->available = true;
        out->active_size = header->total_size;
        memcpy(out->avatar_id, header->avatar_id, sizeof(out->avatar_id));
        format_sha256(header->content_sha256, out->sha256);
    }
    for (int slot = 0; slot < PET_SLOT_COUNT; ++slot) {
        codex_pet_storage_slot_status_t *slot_status = &out->slots[slot];
        if (!s_slots[slot].valid) continue;
        const codex_pet_package_header_t *header = &s_slots[slot].header;
        slot_status->available = true;
        slot_status->size = header->total_size;
        slot_status->generation = header->generation;
        memcpy(slot_status->avatar_id, header->avatar_id,
               sizeof(slot_status->avatar_id));
        format_sha256(header->content_sha256, slot_status->sha256);
    }
}

const uint8_t *codex_pet_storage_active_data(void) {
    return s_active_data;
}

const codex_pet_package_header_t *codex_pet_storage_active_header(void) {
    return s_active_slot >= 0 && s_slots[s_active_slot].valid
               ? &s_slots[s_active_slot].header
               : NULL;
}

void codex_pet_storage_release_mapping(void) {
    if (s_active_map) {
        esp_partition_munmap(s_active_map);
        s_active_map = 0;
        s_active_data = NULL;
    }
}

esp_err_t codex_pet_storage_map_active(void) {
    if (s_transfer.active || s_active_slot < 0 || !s_slots[s_active_slot].valid) return ESP_ERR_INVALID_STATE;
    return s_active_map ? ESP_OK : map_active_slot(s_active_slot);
}

void codex_pet_storage_restore_active(int slot) {
    codex_pet_storage_release_mapping();
    // 热加载失败仍显示旧 PSRAM 素材；新包保留为备用槽，允许稍后重试。
    s_active_slot = slot >= 0 && slot < PET_SLOT_COUNT && s_slots[slot].valid ? slot : -1;
}
