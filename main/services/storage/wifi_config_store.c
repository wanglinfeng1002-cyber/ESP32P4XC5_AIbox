#include "wifi_config_store.h"

#include <string.h>

#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "wifi_config";

#define WIFI_CONFIG_NAMESPACE "wifi_config"
#define WIFI_CONFIG_KEY_SSID "ssid"
#define WIFI_CONFIG_KEY_PASSWORD "password"

static void wifi_config_store_reset(wifi_config_store_t *config) {
  if (!config) {
    return;
  }
  memset(config, 0, sizeof(*config));
}

esp_err_t wifi_config_store_load(wifi_config_store_t *config) {
  if (!config) {
    return ESP_ERR_INVALID_ARG;
  }

  wifi_config_store_reset(config);

  nvs_handle_t handle;
  esp_err_t err = nvs_open(WIFI_CONFIG_NAMESPACE, NVS_READONLY, &handle);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    ESP_LOGW(TAG, "⚠️ NVS 中还没有配网信息");
    return ESP_OK;
  }
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "❌ 打开配网 NVS 失败: %s", esp_err_to_name(err));
    return err;
  }

  size_t ssid_len = sizeof(config->ssid);
  err = nvs_get_str(handle, WIFI_CONFIG_KEY_SSID, config->ssid, &ssid_len);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    nvs_close(handle);
    ESP_LOGW(TAG, "⚠️ NVS 中缺少 Wi-Fi 名称");
    return ESP_OK;
  }
  if (err != ESP_OK) {
    nvs_close(handle);
    ESP_LOGE(TAG, "❌ 读取 Wi-Fi 名称失败: %s", esp_err_to_name(err));
    return err;
  }

  size_t password_len = sizeof(config->password);
  err = nvs_get_str(handle, WIFI_CONFIG_KEY_PASSWORD, config->password,
                    &password_len);
  nvs_close(handle);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    config->password[0] = '\0';
  } else if (err != ESP_OK) {
    ESP_LOGE(TAG, "❌ 读取 Wi-Fi 密码失败: %s", esp_err_to_name(err));
    return err;
  }

  config->valid = config->ssid[0] != '\0';
  ESP_LOGI(TAG, "✅ 已从 NVS 加载配网信息: SSID=%s", config->ssid);
  return ESP_OK;
}

esp_err_t wifi_config_store_save(const char *ssid, const char *password) {
  if (!ssid || ssid[0] == '\0') {
    return ESP_ERR_INVALID_ARG;
  }

  size_t ssid_len = strlen(ssid);
  size_t password_len = password ? strlen(password) : 0;
  if (ssid_len > WIFI_CONFIG_STORE_SSID_MAX_LEN ||
      password_len > WIFI_CONFIG_STORE_PASSWORD_MAX_LEN) {
    return ESP_ERR_INVALID_SIZE;
  }

  nvs_handle_t handle;
  esp_err_t err = nvs_open(WIFI_CONFIG_NAMESPACE, NVS_READWRITE, &handle);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "❌ 打开配网 NVS 失败: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_set_str(handle, WIFI_CONFIG_KEY_SSID, ssid);
  if (err == ESP_OK) {
    err = nvs_set_str(handle, WIFI_CONFIG_KEY_PASSWORD, password ? password : "");
  }
  if (err == ESP_OK) {
    err = nvs_commit(handle);
  }

  nvs_close(handle);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "💾 配网信息已保存到 NVS: SSID=%s", ssid);
  } else {
    ESP_LOGE(TAG, "❌ 保存配网信息失败: %s", esp_err_to_name(err));
  }
  return err;
}

esp_err_t wifi_config_store_clear(void) {
  nvs_handle_t handle;
  esp_err_t err = nvs_open(WIFI_CONFIG_NAMESPACE, NVS_READWRITE, &handle);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    return ESP_OK;
  }
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "❌ 打开配网 NVS 失败: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_erase_all(handle);
  if (err == ESP_OK) {
    err = nvs_commit(handle);
  }
  nvs_close(handle);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "💾 已清除 NVS 配网信息");
  } else {
    ESP_LOGE(TAG, "❌ 清除配网信息失败: %s", esp_err_to_name(err));
  }
  return err;
}
