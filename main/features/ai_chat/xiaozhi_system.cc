// -*- coding: utf-8 -*-
#include "xiaozhi_system.h"

#include <cstdio>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "sdkconfig.h"
#include "xiaozhi_settings.h"

static const char *TAG = "xz_system";

namespace xiaozhi {

namespace {

bool IsUuidLike(const std::string &id) {
  return id.size() == 36 && id[8] == '-' && id[13] == '-' && id[18] == '-' &&
         id[23] == '-';
}

std::string GenerateUuid() {
  uint8_t uuid[16];
  esp_fill_random(uuid, sizeof(uuid));
  uuid[6] = (uuid[6] & 0x0F) | 0x40;
  uuid[8] = (uuid[8] & 0x3F) | 0x80;

  char text[37];
  std::snprintf(text, sizeof(text),
                "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-"
                "%02x%02x%02x%02x%02x%02x",
                uuid[0], uuid[1], uuid[2], uuid[3], uuid[4], uuid[5],
                uuid[6], uuid[7], uuid[8], uuid[9], uuid[10], uuid[11],
                uuid[12], uuid[13], uuid[14], uuid[15]);
  return text;
}

uint32_t FlashSize() {
  uint32_t flash_size = 0;
  if (esp_flash_get_size(NULL, &flash_size) != ESP_OK) {
    ESP_LOGW(TAG, "⚠️ 读取 Flash 容量失败");
  }
  return flash_size;
}

void AddApplicationJson(cJSON *root) {
  const esp_app_desc_t *app = esp_app_get_description();
  cJSON *application = cJSON_AddObjectToObject(root, "application");
  cJSON_AddStringToObject(application, "name",
                          app ? app->project_name : "unknown");
  cJSON_AddStringToObject(application, "version",
                          app ? app->version : "unknown");

  char compile_time[40];
  std::snprintf(compile_time, sizeof(compile_time), "%sT%sZ",
                app ? app->date : "unknown", app ? app->time : "unknown");
  cJSON_AddStringToObject(application, "compile_time", compile_time);
  cJSON_AddStringToObject(application, "idf_version",
                          app ? app->idf_ver : "unknown");

  char sha256[65] = {0};
  if (app) {
    for (int i = 0; i < 32; ++i) {
      std::snprintf(sha256 + i * 2, sizeof(sha256) - i * 2, "%02x",
                    app->app_elf_sha256[i]);
    }
  }
  cJSON_AddStringToObject(application, "elf_sha256", sha256);
}

void AddPartitionJson(cJSON *root) {
  cJSON *partitions = cJSON_AddArrayToObject(root, "partition_table");
  esp_partition_iterator_t it =
      esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY,
                         NULL);
  while (it) {
    const esp_partition_t *partition = esp_partition_get(it);
    cJSON *item = cJSON_CreateObject();
    cJSON_AddStringToObject(item, "label", partition->label);
    cJSON_AddNumberToObject(item, "type", partition->type);
    cJSON_AddNumberToObject(item, "subtype", partition->subtype);
    cJSON_AddNumberToObject(item, "address", partition->address);
    cJSON_AddNumberToObject(item, "size", partition->size);
    cJSON_AddItemToArray(partitions, item);
    it = esp_partition_next(it);
  }
  esp_partition_iterator_release(it);
}

}  // namespace

const char *BoardType() { return "sila-p4-6.2in-box"; }

const char *BoardName() { return "SILA P4 6.2IN BOX"; }

std::string MacAddress() {
  uint8_t mac[6] = {0};
  esp_err_t err = esp_wifi_get_mac(WIFI_IF_STA, mac);
  if (err != ESP_OK) {
    err = esp_efuse_mac_get_default(mac);
  }
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "⚠️ 读取 MAC 失败: %s", esp_err_to_name(err));
    return "00:00:00:00:00:00";
  }

  char text[18];
  std::snprintf(text, sizeof(text), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0],
                mac[1], mac[2], mac[3], mac[4], mac[5]);
  return text;
}

std::string ClientId() {
  Settings settings("xz_system", true);
  std::string id = settings.GetString("client_id");
  if (IsUuidLike(id)) {
    return id;
  }

  id = GenerateUuid();
  settings.SetString("client_id", id);
  ESP_LOGI(TAG, "💾 已生成小智 Client-Id: %s", id.c_str());
  return id;
}

std::string UserAgent() {
  const esp_app_desc_t *app = esp_app_get_description();
  char text[160];
  std::snprintf(text, sizeof(text), "%s/%s", BoardName(),
                app ? app->version : "unknown");
  return text;
}

std::string SystemInfoJson() {
  esp_chip_info_t chip;
  esp_chip_info(&chip);

  cJSON *root = cJSON_CreateObject();
  cJSON_AddNumberToObject(root, "version", 2);
  cJSON_AddStringToObject(root, "language", "zh-CN");
  cJSON_AddNumberToObject(root, "flash_size", FlashSize());
  cJSON_AddStringToObject(root, "minimum_free_heap_size",
                          std::to_string(esp_get_minimum_free_heap_size())
                              .c_str());
  cJSON_AddStringToObject(root, "mac_address", MacAddress().c_str());
  cJSON_AddStringToObject(root, "uuid", ClientId().c_str());
  cJSON_AddStringToObject(root, "chip_model_name", CONFIG_IDF_TARGET);

  cJSON *chip_info = cJSON_AddObjectToObject(root, "chip_info");
  cJSON_AddNumberToObject(chip_info, "model", chip.model);
  cJSON_AddNumberToObject(chip_info, "cores", chip.cores);
  cJSON_AddNumberToObject(chip_info, "revision", chip.revision);
  cJSON_AddNumberToObject(chip_info, "features", chip.features);

  AddApplicationJson(root);
  AddPartitionJson(root);

  const esp_partition_t *ota_partition = esp_ota_get_running_partition();
  cJSON *ota = cJSON_AddObjectToObject(root, "ota");
  cJSON_AddStringToObject(ota, "label",
                          ota_partition ? ota_partition->label : "unknown");

  cJSON *display = cJSON_AddObjectToObject(root, "display");
  cJSON_AddBoolToObject(display, "monochrome", false);
  cJSON_AddNumberToObject(display, "width", 1280);
  cJSON_AddNumberToObject(display, "height", 452);

  cJSON *board = cJSON_AddObjectToObject(root, "board");
  cJSON_AddStringToObject(board, "type", BoardType());
  cJSON_AddStringToObject(board, "name", BoardName());
  cJSON_AddStringToObject(board, "mac", MacAddress().c_str());

  char *json = cJSON_PrintUnformatted(root);
  std::string result = json ? json : "{}";
  if (json) {
    cJSON_free(json);
  }
  cJSON_Delete(root);
  return result;
}

}  // namespace xiaozhi
