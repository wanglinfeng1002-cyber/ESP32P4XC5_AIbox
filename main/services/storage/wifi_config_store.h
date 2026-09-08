#ifndef WIFI_CONFIG_STORE_H
#define WIFI_CONFIG_STORE_H

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_CONFIG_STORE_SSID_MAX_LEN 32
#define WIFI_CONFIG_STORE_PASSWORD_MAX_LEN 64

typedef struct {
  char ssid[WIFI_CONFIG_STORE_SSID_MAX_LEN + 1];
  char password[WIFI_CONFIG_STORE_PASSWORD_MAX_LEN + 1];
  bool valid;
} wifi_config_store_t;

esp_err_t wifi_config_store_load(wifi_config_store_t *config);
esp_err_t wifi_config_store_save(const char *ssid, const char *password);
esp_err_t wifi_config_store_clear(void);

#ifdef __cplusplus
}
#endif

#endif
