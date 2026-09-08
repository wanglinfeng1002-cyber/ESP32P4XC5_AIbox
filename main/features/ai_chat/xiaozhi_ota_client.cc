// -*- coding: utf-8 -*-
#include "xiaozhi_ota_client.h"

#include <cstring>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "xiaozhi_settings.h"
#include "xiaozhi_system.h"

static const char *TAG = "xz_ota";
static constexpr const char *kDefaultOtaUrl =
    "https://api.tenclass.net/xiaozhi/ota/";
static constexpr size_t kMaxOtaResponseSize = 24 * 1024;

namespace xiaozhi {

namespace {

void LogInternalHeap(const char *stage) {
  ESP_LOGI(TAG, "📊 %s 内部RAM 可用=%u 最大连续=%u", stage,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL |
                                             MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL |
                                                      MALLOC_CAP_8BIT));
}

esp_err_t HttpEventHandler(esp_http_client_event_t *evt) {
  if (evt->event_id != HTTP_EVENT_ON_DATA || evt->data_len <= 0 ||
      !evt->data) {
    return ESP_OK;
  }

  auto *response = static_cast<std::string *>(evt->user_data);
  if (!response) {
    return ESP_OK;
  }
  if (response->size() + evt->data_len > kMaxOtaResponseSize) {
    ESP_LOGW(TAG, "⚠️ OTA 响应过大，截断后续数据");
    return ESP_OK;
  }
  response->append(static_cast<const char *>(evt->data), evt->data_len);
  return ESP_OK;
}

}  // namespace

std::string OtaClient::CheckUrl() {
  Settings settings("wifi", false);
  std::string url = settings.GetString("ota_url");
  return url.empty() ? kDefaultOtaUrl : url;
}

esp_err_t OtaClient::Request(const char *method, const std::string &url,
                             const std::string &body, std::string *response,
                             int *status_code) {
  if (!response || !status_code) {
    return ESP_ERR_INVALID_ARG;
  }
  response->clear();
  *status_code = 0;

  esp_http_client_config_t cfg = {};
  cfg.url = url.c_str();
  cfg.event_handler = HttpEventHandler;
  cfg.user_data = response;
  cfg.timeout_ms = 15000;
  cfg.buffer_size = 512;
  cfg.buffer_size_tx = 512;
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.keep_alive_enable = false;

  LogInternalHeap("小智 OTA init 前");
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (!client) {
    LogInternalHeap("小智 OTA init 失败后");
    ESP_LOGE(TAG, "❌ 创建 OTA HTTP 客户端失败");
    return ESP_FAIL;
  }

  std::string user_agent = UserAgent();
  std::string mac = MacAddress();
  std::string client_id = ClientId();
  esp_http_client_set_header(client, "Activation-Version", "1");
  esp_http_client_set_header(client, "Device-Id", mac.c_str());
  esp_http_client_set_header(client, "Client-Id", client_id.c_str());
  esp_http_client_set_header(client, "User-Agent", user_agent.c_str());
  esp_http_client_set_header(client, "Accept-Language", "zh-CN");
  esp_http_client_set_header(client, "Content-Type", "application/json");

  if (std::strcmp(method, "POST") == 0) {
    esp_http_client_set_method(client, HTTP_METHOD_POST);
    esp_http_client_set_post_field(client, body.c_str(), body.size());
  } else {
    esp_http_client_set_method(client, HTTP_METHOD_GET);
  }

  ESP_LOGI(TAG, "🌐 请求小智 OTA: %s %s", method, url.c_str());
  LogInternalHeap("小智 OTA perform 前");
  esp_err_t err = esp_http_client_perform(client);
  if (err == ESP_OK) {
    *status_code = esp_http_client_get_status_code(client);
    ESP_LOGI(TAG, "📥 小智 OTA 响应 status=%d len=%u", *status_code,
             (unsigned)response->size());
  } else {
    ESP_LOGW(TAG, "⚠️ 小智 OTA 请求失败: %s", esp_err_to_name(err));
  }

  esp_http_client_cleanup(client);
  LogInternalHeap("小智 OTA cleanup 后");
  return err;
}

void OtaClient::SaveConfigObject(const char *ns, const cJSON *object) {
  if (!cJSON_IsObject(object)) {
    return;
  }

  Settings settings(ns, true);
  const cJSON *item = nullptr;
  cJSON_ArrayForEach(item, object) {
    if (!item || !item->string) {
      continue;
    }
    if (cJSON_IsString(item)) {
      settings.SetString(item->string, item->valuestring ? item->valuestring : "");
    } else if (cJSON_IsNumber(item)) {
      settings.SetInt(item->string, item->valueint);
    } else if (cJSON_IsBool(item)) {
      settings.SetBool(item->string, cJSON_IsTrue(item));
    }
  }
  ESP_LOGI(TAG, "💾 已保存小智 %s 配置", ns);
}

esp_err_t OtaClient::CheckVersion(OtaCheckResult *out) {
  if (!out) {
    return ESP_ERR_INVALID_ARG;
  }
  *out = OtaCheckResult{};

  std::string response;
  int status = 0;
  std::string body = SystemInfoJson();
  esp_err_t err = Request("POST", CheckUrl(), body, &response, &status);
  if (err != ESP_OK) {
    return err;
  }
  if (status != 200) {
    ESP_LOGW(TAG, "⚠️ 小智 OTA 状态码异常: %d body=%s", status,
             response.c_str());
    return ESP_FAIL;
  }

  cJSON *root = cJSON_Parse(response.c_str());
  if (!root) {
    ESP_LOGE(TAG, "❌ 小智 OTA JSON 解析失败");
    return ESP_ERR_INVALID_RESPONSE;
  }

  cJSON *mqtt = cJSON_GetObjectItem(root, "mqtt");
  if (cJSON_IsObject(mqtt)) {
    SaveConfigObject("mqtt", mqtt);
    out->mqtt_config = true;
  }

  cJSON *websocket = cJSON_GetObjectItem(root, "websocket");
  if (cJSON_IsObject(websocket)) {
    SaveConfigObject("websocket", websocket);
    out->websocket_config = true;
  }

  cJSON *activation = cJSON_GetObjectItem(root, "activation");
  if (cJSON_IsObject(activation)) {
    cJSON *message = cJSON_GetObjectItem(activation, "message");
    if (cJSON_IsString(message)) {
      out->message = message->valuestring;
    }
    cJSON *code = cJSON_GetObjectItem(activation, "code");
    if (cJSON_IsString(code)) {
      out->code = code->valuestring;
      out->activation_code = true;
    }
    cJSON *challenge = cJSON_GetObjectItem(activation, "challenge");
    if (cJSON_IsString(challenge)) {
      out->challenge = challenge->valuestring;
      out->activation_challenge = true;
    }
    cJSON *timeout_ms = cJSON_GetObjectItem(activation, "timeout_ms");
    if (cJSON_IsNumber(timeout_ms)) {
      out->activation_timeout_ms = timeout_ms->valueint;
    }
  }

  ESP_LOGI(TAG, "✅ 小智 OTA 配置检查完成 mqtt=%d ws=%d active=%d",
           out->mqtt_config, out->websocket_config,
           out->activation_code || out->activation_challenge);
  cJSON_Delete(root);
  return ESP_OK;
}

esp_err_t OtaClient::Activate(const OtaCheckResult &result) {
  if (!result.activation_challenge) {
    ESP_LOGW(TAG, "⚠️ 当前没有小智激活挑战，跳过激活请求");
    return ESP_ERR_INVALID_STATE;
  }

  std::string url = CheckUrl();
  if (!url.empty() && url.back() != '/') {
    url += "/";
  }
  url += "activate";

  std::string response;
  int status = 0;
  esp_err_t err = Request("POST", url, "{}", &response, &status);
  if (err != ESP_OK) {
    return err;
  }
  if (status == 202) {
    return ESP_ERR_TIMEOUT;
  }
  if (status != 200) {
    ESP_LOGW(TAG, "⚠️ 小智激活失败 status=%d body=%s", status,
             response.c_str());
    return ESP_FAIL;
  }
  ESP_LOGI(TAG, "✅ 小智激活成功");
  return ESP_OK;
}

}  // namespace xiaozhi
