#ifndef WIFI_SCANNER_H
#define WIFI_SCANNER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_SCANNER_MAX_APS 24
#define WIFI_SCANNER_SSID_MAX_LEN 32

typedef struct {
  char ssid[WIFI_SCANNER_SSID_MAX_LEN + 1];
  int8_t rssi;
  uint8_t channel;
  uint8_t auth_mode;  // wifi_auth_mode_t, WIFI_AUTH_OPEN==0
} wifi_scanner_ap_t;

typedef struct {
  wifi_scanner_ap_t aps[WIFI_SCANNER_MAX_APS];
  size_t count;
} wifi_scanner_scan_result_t;

typedef enum {
  WIFI_SCANNER_EVT_SCAN_STARTED,
  WIFI_SCANNER_EVT_SCAN_DONE,         // data = const wifi_scanner_scan_result_t*
  WIFI_SCANNER_EVT_SCAN_FAILED,
  WIFI_SCANNER_EVT_CONNECTING,        // data = const char* ssid
  WIFI_SCANNER_EVT_CONNECTED,         // data = const char* ip
  WIFI_SCANNER_EVT_CONNECT_FAILED,    // data = NULL
  WIFI_SCANNER_EVT_DISCONNECTED,
} wifi_scanner_event_t;

typedef void (*wifi_scanner_event_cb_t)(wifi_scanner_event_t evt,
                                        const void *data, void *user_ctx);

// 初始化 netif/event_loop/wifi (NVS 必须已初始化)
esp_err_t wifi_scanner_init(wifi_scanner_event_cb_t cb, void *user_ctx);

// 触发一次主动扫描, 完成后通过事件回调返回结果
esp_err_t wifi_scanner_start_scan(void);

// 用指定凭据连接, 失败/成功通过事件回调通知
esp_err_t wifi_scanner_connect(const char *ssid, const char *password);

// 主动断开
esp_err_t wifi_scanner_disconnect(void);

bool wifi_scanner_is_connected(void);

// 📶 读取当前已连接 AP 的实时 RSSI，用于主页 Wi-Fi 信号图标动态刷新
esp_err_t wifi_scanner_get_rssi(int8_t *rssi);

#ifdef __cplusplus
}
#endif

#endif
