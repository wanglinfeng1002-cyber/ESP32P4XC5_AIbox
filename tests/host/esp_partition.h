#pragma once
typedef struct { int unused; } esp_partition_t;
#define ESP_PARTITION_TYPE_DATA 1
#define ESP_PARTITION_SUBTYPE_DATA_FAT 2
const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *label);
