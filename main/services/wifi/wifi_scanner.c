#include "wifi_scanner.h"

#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_defaults.h"
#include "esp_private/wifi.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "esp_wifi_netif.h"

static const char *TAG = "wifi_scanner";

// 单实例: 用户回调 + 上下文 + 状态
static struct {
  bool initialized;
  bool connected;
  bool scanning;
  bool connect_pending;
  bool netif_start_requested;
  esp_netif_t *sta_netif;
  esp_event_handler_instance_t netif_start_inst;
  esp_event_handler_instance_t netif_stop_inst;
  esp_event_handler_instance_t netif_connected_inst;
  esp_event_handler_instance_t netif_disconnected_inst;
  esp_event_handler_instance_t netif_got_ip_inst;
  esp_event_handler_instance_t wifi_inst;
  esp_event_handler_instance_t ip_inst;
  wifi_scanner_event_cb_t cb;
  void *user_ctx;
} s_state = {0};

static void wifi_scanner_emit(wifi_scanner_event_t evt, const void *data) {
  if (s_state.cb) {
    s_state.cb(evt, data, s_state.user_ctx);
  }
}

// 排序: rssi 降序
static int ap_compare_rssi_desc(const void *a, const void *b) {
  const wifi_ap_record_t *ra = (const wifi_ap_record_t *)a;
  const wifi_ap_record_t *rb = (const wifi_ap_record_t *)b;
  return (int)rb->rssi - (int)ra->rssi;
}

static void wifi_scanner_handle_scan_done(void) {
  s_state.scanning = false;

  uint16_t ap_num = 0;
  esp_wifi_scan_get_ap_num(&ap_num);
  if (ap_num == 0) {
    wifi_scanner_scan_result_t empty = {.count = 0};
    wifi_scanner_emit(WIFI_SCANNER_EVT_SCAN_DONE, &empty);
    return;
  }

  // 限制最多取 WIFI_SCANNER_MAX_APS 条 (协处理器一次能给 ~32 条)
  uint16_t fetch = ap_num > 64 ? 64 : ap_num;
  wifi_ap_record_t *raw =
      (wifi_ap_record_t *)malloc(fetch * sizeof(wifi_ap_record_t));
  if (!raw) {
    ESP_LOGE(TAG, "❌ 扫描结果分配失败 (%u)", fetch);
    wifi_scanner_emit(WIFI_SCANNER_EVT_SCAN_FAILED, NULL);
    return;
  }

  esp_err_t err = esp_wifi_scan_get_ap_records(&fetch, raw);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "❌ esp_wifi_scan_get_ap_records: %s", esp_err_to_name(err));
    free(raw);
    wifi_scanner_emit(WIFI_SCANNER_EVT_SCAN_FAILED, NULL);
    return;
  }

  qsort(raw, fetch, sizeof(wifi_ap_record_t), ap_compare_rssi_desc);

  // 去重 SSID, 保留最强信号
  static wifi_scanner_scan_result_t result;
  result.count = 0;
  for (uint16_t i = 0; i < fetch && result.count < WIFI_SCANNER_MAX_APS; i++) {
    const char *ssid = (const char *)raw[i].ssid;
    if (ssid[0] == '\0') continue;
    bool dup = false;
    for (size_t j = 0; j < result.count; j++) {
      if (strncmp(result.aps[j].ssid, ssid, WIFI_SCANNER_SSID_MAX_LEN) == 0) {
        dup = true;
        break;
      }
    }
    if (dup) continue;
    wifi_scanner_ap_t *out = &result.aps[result.count++];
    strncpy(out->ssid, ssid, WIFI_SCANNER_SSID_MAX_LEN);
    out->ssid[WIFI_SCANNER_SSID_MAX_LEN] = '\0';
    out->rssi = raw[i].rssi;
    out->channel = raw[i].primary;
    out->auth_mode = (uint8_t)raw[i].authmode;
  }
  free(raw);

  ESP_LOGI(TAG, "✅ 扫描完成, 共 %zu 个 AP", result.count);
  for (size_t i = 0; i < result.count; i++) {
    ESP_LOGI(TAG, "  [%2zu] %-32s ch=%2u rssi=%d auth=%u", i,
             result.aps[i].ssid, result.aps[i].channel, result.aps[i].rssi,
             result.aps[i].auth_mode);
  }

  wifi_scanner_emit(WIFI_SCANNER_EVT_SCAN_DONE, &result);
}

static esp_err_t wifi_scanner_netif_start_once(esp_event_base_t base,
                                               int32_t id, void *data) {
  if (!s_state.sta_netif) {
    return ESP_ERR_INVALID_STATE;
  }
  if (s_state.netif_start_requested ||
      esp_netif_is_netif_up(s_state.sta_netif)) {
    ESP_LOGW(TAG, "⚠️ Hosted Wi-Fi 重复上报 STA_START, 已忽略 netif 启动请求");
    return ESP_OK;
  }
  s_state.netif_start_requested = true;

  wifi_netif_driver_t driver = esp_netif_get_io_driver(s_state.sta_netif);
  if (!driver) {
    s_state.netif_start_requested = false;
    ESP_LOGE(TAG, "❌ Hosted Wi-Fi netif 缺少驱动句柄");
    return ESP_FAIL;
  }

  uint8_t mac[6] = {0};
  esp_err_t err = esp_wifi_get_if_mac(driver, mac);
  if (err != ESP_OK) {
    s_state.netif_start_requested = false;
    ESP_LOGE(TAG, "❌ 获取 Hosted Wi-Fi MAC 失败: %s", esp_err_to_name(err));
    return err;
  }

  if (esp_wifi_is_if_ready_when_started(driver)) {
    err = esp_wifi_register_if_rxcb(driver, esp_netif_receive, s_state.sta_netif);
    if (err != ESP_OK) {
      s_state.netif_start_requested = false;
      ESP_LOGE(TAG, "❌ 注册 Hosted Wi-Fi 启动接收回调失败: %s",
               esp_err_to_name(err));
      return err;
    }
  }

  // ⚠️ 复刻 ESP-IDF v5.5.4 默认 Wi-Fi handler 的私有 netstack buffer 回调绑定。
  err = esp_wifi_internal_reg_netstack_buf_cb(esp_netif_netstack_buf_ref,
                                             esp_netif_netstack_buf_free);
  if (err != ESP_OK) {
    s_state.netif_start_requested = false;
    ESP_LOGE(TAG, "❌ 注册 Hosted Wi-Fi netstack 回调失败: %s",
             esp_err_to_name(err));
    return err;
  }

  esp_netif_set_mac(s_state.sta_netif, mac);
  esp_netif_action_start(s_state.sta_netif, base, id, data);
  return ESP_OK;
}

static void wifi_scanner_netif_start_handler(void *arg, esp_event_base_t base,
                                             int32_t id, void *data) {
  wifi_scanner_netif_start_once(base, id, data);
}

static void wifi_scanner_netif_stop_handler(void *arg, esp_event_base_t base,
                                            int32_t id, void *data) {
  if (s_state.sta_netif) {
    s_state.netif_start_requested = false;
    esp_netif_action_stop(s_state.sta_netif, base, id, data);
  }
}

static void wifi_scanner_netif_connected_handler(void *arg,
                                                 esp_event_base_t base,
                                                 int32_t id, void *data) {
  if (!s_state.sta_netif) {
    return;
  }

  wifi_netif_driver_t driver = esp_netif_get_io_driver(s_state.sta_netif);
  if (!driver) {
    ESP_LOGE(TAG, "❌ Hosted Wi-Fi 连接事件缺少驱动句柄");
    return;
  }

  if (!esp_wifi_is_if_ready_when_started(driver)) {
    esp_err_t err =
        esp_wifi_register_if_rxcb(driver, esp_netif_receive, s_state.sta_netif);
    if (err != ESP_OK) {
      ESP_LOGE(TAG, "❌ 注册 Hosted Wi-Fi 连接接收回调失败: %s",
               esp_err_to_name(err));
      return;
    }
  }
  esp_netif_action_connected(s_state.sta_netif, base, id, data);
}

static void wifi_scanner_netif_disconnected_handler(void *arg,
                                                    esp_event_base_t base,
                                                    int32_t id, void *data) {
  if (s_state.sta_netif) {
    esp_netif_action_disconnected(s_state.sta_netif, base, id, data);
  }
}

static void wifi_scanner_netif_got_ip_handler(void *arg, esp_event_base_t base,
                                              int32_t id, void *data) {
  if (!s_state.sta_netif) {
    return;
  }

  esp_err_t err = esp_wifi_internal_set_sta_ip();
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "❌ 同步 Hosted Wi-Fi STA IP 到从机失败: %s",
             esp_err_to_name(err));
  }
  esp_netif_action_got_ip(s_state.sta_netif, base, id, data);
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id,
                               void *data) {
  if (base != WIFI_EVENT) return;

  switch (id) {
    case WIFI_EVENT_STA_START:
      ESP_LOGI(TAG, "📡 STA_START");
      break;
    case WIFI_EVENT_SCAN_DONE:
      wifi_scanner_handle_scan_done();
      break;
    case WIFI_EVENT_STA_CONNECTED:
      ESP_LOGI(TAG, "📡 已关联到 AP, 等待 IP...");
      break;
    case WIFI_EVENT_STA_DISCONNECTED: {
      wifi_event_sta_disconnected_t *evt =
          (wifi_event_sta_disconnected_t *)data;
      ESP_LOGW(TAG, "⚠️ 断开, reason=%d", (int)evt->reason);
      bool was_connected = s_state.connected;
      s_state.connected = false;
      if (s_state.connect_pending) {
        s_state.connect_pending = false;
        wifi_scanner_emit(WIFI_SCANNER_EVT_CONNECT_FAILED, NULL);
      } else if (was_connected) {
        wifi_scanner_emit(WIFI_SCANNER_EVT_DISCONNECTED, NULL);
      }
      break;
    }
    default:
      break;
  }
}

static void ip_event_handler(void *arg, esp_event_base_t base, int32_t id,
                             void *data) {
  if (base != IP_EVENT || id != IP_EVENT_STA_GOT_IP) return;

  ip_event_got_ip_t *evt = (ip_event_got_ip_t *)data;
  static char ip_str[16];
  esp_ip4addr_ntoa(&evt->ip_info.ip, ip_str, sizeof(ip_str));
  ESP_LOGI(TAG, "✅ 已连接, IP=%s", ip_str);

  s_state.connected = true;
  s_state.connect_pending = false;
  wifi_scanner_emit(WIFI_SCANNER_EVT_CONNECTED, ip_str);
}

esp_err_t wifi_scanner_init(wifi_scanner_event_cb_t cb, void *user_ctx) {
  if (s_state.initialized) {
    s_state.cb = cb;
    s_state.user_ctx = user_ctx;
    return ESP_OK;
  }

  esp_err_t err;

  err = esp_netif_init();
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
    ESP_LOGE(TAG, "❌ esp_netif_init: %s", esp_err_to_name(err));
    return err;
  }

  err = esp_event_loop_create_default();
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
    ESP_LOGE(TAG, "❌ esp_event_loop_create_default: %s", esp_err_to_name(err));
    return err;
  }

  esp_netif_inherent_config_t sta_netif_cfg = ESP_NETIF_INHERENT_DEFAULT_WIFI_STA();
  s_state.sta_netif = esp_netif_create_wifi(WIFI_IF_STA, &sta_netif_cfg);
  if (!s_state.sta_netif) {
    ESP_LOGE(TAG, "❌ esp_netif_create_wifi(WIFI_IF_STA) 失败");
    return ESP_FAIL;
  }

  wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
  init_cfg.nvs_enable = false;  // 我们自己管 NVS, 不让 wifi 重复读写
  err = esp_wifi_init(&init_cfg);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "❌ esp_wifi_init: %s", esp_err_to_name(err));
    return err;
  }

  err = esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_STA_START,
                                            &wifi_scanner_netif_start_handler,
                                            NULL, &s_state.netif_start_inst);
  if (err != ESP_OK) return err;

  err = esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_STA_STOP,
                                            &wifi_scanner_netif_stop_handler,
                                            NULL, &s_state.netif_stop_inst);
  if (err != ESP_OK) return err;

  err = esp_event_handler_instance_register(
      WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, &wifi_scanner_netif_connected_handler,
      NULL, &s_state.netif_connected_inst);
  if (err != ESP_OK) return err;

  err = esp_event_handler_instance_register(
      WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
      &wifi_scanner_netif_disconnected_handler, NULL,
      &s_state.netif_disconnected_inst);
  if (err != ESP_OK) return err;

  err = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                            &wifi_scanner_netif_got_ip_handler,
                                            NULL, &s_state.netif_got_ip_inst);
  if (err != ESP_OK) return err;

  err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                            &wifi_event_handler, NULL,
                                            &s_state.wifi_inst);
  if (err != ESP_OK) return err;

  err = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                            &ip_event_handler, NULL,
                                            &s_state.ip_inst);
  if (err != ESP_OK) return err;

  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
  ESP_ERROR_CHECK(esp_wifi_start());

  s_state.cb = cb;
  s_state.user_ctx = user_ctx;
  s_state.initialized = true;
  ESP_LOGI(TAG, "✅ wifi_scanner 初始化完成");
  return ESP_OK;
}

esp_err_t wifi_scanner_start_scan(void) {
  if (!s_state.initialized) return ESP_ERR_INVALID_STATE;
  if (s_state.scanning) {
    ESP_LOGW(TAG, "⚠️ 扫描已在进行中, 忽略");
    return ESP_OK;
  }

  // active 扫描 + 全信道, 单信道 ~120ms 上限, 总耗时 ~1.5-2.5s
  wifi_scan_config_t cfg = {
      .ssid = NULL,
      .bssid = NULL,
      .channel = 0,
      .show_hidden = false,
      .scan_type = WIFI_SCAN_TYPE_ACTIVE,
      .scan_time.active.min = 80,
      .scan_time.active.max = 120,
  };

  esp_err_t err = esp_wifi_scan_start(&cfg, false);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "❌ esp_wifi_scan_start: %s", esp_err_to_name(err));
    return err;
  }
  s_state.scanning = true;
  ESP_LOGI(TAG, "🔍 开始扫描...");
  wifi_scanner_emit(WIFI_SCANNER_EVT_SCAN_STARTED, NULL);
  return ESP_OK;
}

esp_err_t wifi_scanner_connect(const char *ssid, const char *password) {
  if (!s_state.initialized) return ESP_ERR_INVALID_STATE;
  if (!ssid || ssid[0] == '\0') return ESP_ERR_INVALID_ARG;

  if (s_state.scanning) {
    esp_wifi_scan_stop();
    s_state.scanning = false;
  }

  if (s_state.connected) {
    esp_wifi_disconnect();
    s_state.connected = false;
  }

  wifi_config_t wifi_cfg = {0};
  strncpy((char *)wifi_cfg.sta.ssid, ssid, sizeof(wifi_cfg.sta.ssid) - 1);
  if (password) {
    strncpy((char *)wifi_cfg.sta.password, password,
            sizeof(wifi_cfg.sta.password) - 1);
  }
  wifi_cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
  wifi_cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;

  esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "❌ esp_wifi_set_config: %s", esp_err_to_name(err));
    return err;
  }

  err = esp_wifi_connect();
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "❌ esp_wifi_connect: %s", esp_err_to_name(err));
    return err;
  }

  s_state.connect_pending = true;
  ESP_LOGI(TAG, "🔗 连接 %s...", ssid);
  wifi_scanner_emit(WIFI_SCANNER_EVT_CONNECTING, ssid);
  return ESP_OK;
}

esp_err_t wifi_scanner_disconnect(void) {
  if (!s_state.initialized) return ESP_ERR_INVALID_STATE;
  s_state.connect_pending = false;
  s_state.connected = false;
  return esp_wifi_disconnect();
}

bool wifi_scanner_is_connected(void) { return s_state.connected; }

esp_err_t wifi_scanner_get_rssi(int8_t *rssi) {
  if (!rssi) return ESP_ERR_INVALID_ARG;
  if (!s_state.initialized || !s_state.connected) return ESP_ERR_INVALID_STATE;

  wifi_ap_record_t ap = {0};
  esp_err_t err = esp_wifi_sta_get_ap_info(&ap);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "⚠️ 获取当前 Wi-Fi 信号强度失败: %s", esp_err_to_name(err));
    return err;
  }

  *rssi = ap.rssi;
  return ESP_OK;
}
