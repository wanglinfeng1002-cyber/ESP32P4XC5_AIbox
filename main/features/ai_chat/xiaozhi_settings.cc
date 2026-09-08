// -*- coding: utf-8 -*-
#include "xiaozhi_settings.h"

#include "esp_log.h"

static const char *TAG = "xz_settings";

namespace xiaozhi {

Settings::Settings(const char *ns, bool read_write)
    : ns_(ns), read_write_(read_write) {
  esp_err_t err =
      nvs_open(ns, read_write ? NVS_READWRITE : NVS_READONLY, &handle_);
  if (err == ESP_ERR_NVS_NOT_FOUND && read_write) {
    err = nvs_open(ns, NVS_READWRITE, &handle_);
  }
  if (err != ESP_OK) {
    handle_ = 0;
    ESP_LOGW(TAG, "⚠️ 打开 NVS 命名空间失败 ns=%s err=%s", ns,
             esp_err_to_name(err));
  }
}

Settings::~Settings() {
  if (handle_ == 0) {
    return;
  }
  if (read_write_ && dirty_) {
    esp_err_t err = nvs_commit(handle_);
    if (err != ESP_OK) {
      ESP_LOGW(TAG, "⚠️ 提交 NVS 失败 ns=%s err=%s", ns_, esp_err_to_name(err));
    }
  }
  nvs_close(handle_);
}

std::string Settings::GetString(const char *key,
                                const std::string &default_value) const {
  if (handle_ == 0) {
    return default_value;
  }

  size_t length = 0;
  if (nvs_get_str(handle_, key, nullptr, &length) != ESP_OK || length == 0) {
    return default_value;
  }

  std::string value;
  value.resize(length);
  esp_err_t err = nvs_get_str(handle_, key, value.data(), &length);
  if (err != ESP_OK) {
    return default_value;
  }
  while (!value.empty() && value.back() == '\0') {
    value.pop_back();
  }
  return value;
}

int32_t Settings::GetInt(const char *key, int32_t default_value) const {
  if (handle_ == 0) {
    return default_value;
  }
  int32_t value = default_value;
  if (nvs_get_i32(handle_, key, &value) != ESP_OK) {
    return default_value;
  }
  return value;
}

bool Settings::GetBool(const char *key, bool default_value) const {
  if (handle_ == 0) {
    return default_value;
  }
  uint8_t value = default_value ? 1 : 0;
  if (nvs_get_u8(handle_, key, &value) != ESP_OK) {
    return default_value;
  }
  return value != 0;
}

void Settings::SetString(const char *key, const std::string &value) {
  if (!read_write_ || handle_ == 0) {
    ESP_LOGW(TAG, "⚠️ NVS 未以写模式打开 ns=%s", ns_);
    return;
  }
  esp_err_t err = nvs_set_str(handle_, key, value.c_str());
  if (err == ESP_OK) {
    dirty_ = true;
  } else {
    ESP_LOGW(TAG, "⚠️ 写入字符串失败 ns=%s key=%s err=%s", ns_, key,
             esp_err_to_name(err));
  }
}

void Settings::SetInt(const char *key, int32_t value) {
  if (!read_write_ || handle_ == 0) {
    ESP_LOGW(TAG, "⚠️ NVS 未以写模式打开 ns=%s", ns_);
    return;
  }
  esp_err_t err = nvs_set_i32(handle_, key, value);
  if (err == ESP_OK) {
    dirty_ = true;
  } else {
    ESP_LOGW(TAG, "⚠️ 写入整数失败 ns=%s key=%s err=%s", ns_, key,
             esp_err_to_name(err));
  }
}

void Settings::SetBool(const char *key, bool value) {
  if (!read_write_ || handle_ == 0) {
    ESP_LOGW(TAG, "⚠️ NVS 未以写模式打开 ns=%s", ns_);
    return;
  }
  esp_err_t err = nvs_set_u8(handle_, key, value ? 1 : 0);
  if (err == ESP_OK) {
    dirty_ = true;
  } else {
    ESP_LOGW(TAG, "⚠️ 写入布尔值失败 ns=%s key=%s err=%s", ns_, key,
             esp_err_to_name(err));
  }
}

void Settings::EraseKey(const char *key) {
  if (!read_write_ || handle_ == 0) {
    return;
  }
  esp_err_t err = nvs_erase_key(handle_, key);
  if (err == ESP_OK) {
    dirty_ = true;
  } else if (err != ESP_ERR_NVS_NOT_FOUND) {
    ESP_LOGW(TAG, "⚠️ 删除键失败 ns=%s key=%s err=%s", ns_, key,
             esp_err_to_name(err));
  }
}

}  // namespace xiaozhi
