// -*- coding: utf-8 -*-
#include "stock_store.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "stock_store";

#define NVS_NAMESPACE "stock_app"
#define NVS_KEY_CODES "codes"
#define NVS_KEY_NAMES "names"

esp_err_t stock_store_save(const char codes[][20], const stock_info_t *stocks,
                           int count, int max_stocks) {
  if (!codes || !stocks || count < 0 || max_stocks <= 0) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t h;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "❌ NVS 打开失败: %s", esp_err_to_name(err));
    return err;
  }

  char codes_buf[5 * 20] = {0};
  char names_buf[5 * 34] = {0};
  int safe_count = count > max_stocks ? max_stocks : count;
  if (safe_count > 5) {
    safe_count = 5;
  }

  for (int i = 0; i < safe_count; i++) {
    if (i > 0) {
      strcat(codes_buf, ",");
      strcat(names_buf, "|");
    }
    strncat(codes_buf, codes[i], sizeof(codes_buf) - strlen(codes_buf) - 1);
    strncat(names_buf, stocks[i].name, sizeof(names_buf) - strlen(names_buf) - 1);
  }

  err = nvs_set_str(h, NVS_KEY_CODES, codes_buf);
  if (err == ESP_OK) {
    err = nvs_set_str(h, NVS_KEY_NAMES, names_buf);
  }
  if (err == ESP_OK) {
    err = nvs_commit(h);
  }
  nvs_close(h);

  if (err == ESP_OK) {
    ESP_LOGI(TAG, "💾 自选股已保存: %d 支 [%s]", safe_count, codes_buf);
  } else {
    ESP_LOGE(TAG, "❌ 自选股保存失败: %s", esp_err_to_name(err));
  }
  return err;
}

esp_err_t stock_store_load(char codes[][20], stock_info_t *stocks,
                           int *out_count, int max_stocks) {
  if (!codes || !stocks || !out_count || max_stocks <= 0) {
    return ESP_ERR_INVALID_ARG;
  }

  nvs_handle_t h;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &h);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "⚠️ NVS 无保存数据, 使用默认自选股");
    return err;
  }

  char codes_buf[5 * 20] = {0};
  char names_buf[5 * 34] = {0};
  size_t len = sizeof(codes_buf);
  err = nvs_get_str(h, NVS_KEY_CODES, codes_buf, &len);
  if (err != ESP_OK || len < 6) {
    nvs_close(h);
    return err == ESP_OK ? ESP_ERR_NOT_FOUND : err;
  }

  size_t nlen = sizeof(names_buf);
  nvs_get_str(h, NVS_KEY_NAMES, names_buf, &nlen);
  nvs_close(h);

  int count = 0;
  memset(codes, 0, (size_t)max_stocks * 20);
  char *p = codes_buf;
  while (*p && count < max_stocks) {
    char *comma = strchr(p, ',');
    int slen = comma ? (int)(comma - p) : (int)strlen(p);
    if (slen > 0 && slen < 20) {
      memcpy(codes[count], p, slen);
      codes[count][slen] = '\0';
      snprintf(stocks[count].code, sizeof(stocks[count].code), "%s",
               codes[count]);
      count++;
    }
    if (!comma) {
      break;
    }
    p = comma + 1;
  }

  if (names_buf[0] != '\0') {
    int ni = 0;
    char *np = names_buf;
    while (*np && ni < count) {
      char *sep = strchr(np, '|');
      int name_len = sep ? (int)(sep - np) : (int)strlen(np);
      if (name_len > 0 && name_len < 32) {
        memcpy(stocks[ni].name, np, name_len);
        stocks[ni].name[name_len] = '\0';
      }
      ni++;
      if (!sep) {
        break;
      }
      np = sep + 1;
    }
  }

  *out_count = count;
  ESP_LOGI(TAG, "💾 从 NVS 恢复自选股: %d 支", count);
  return ESP_OK;
}
