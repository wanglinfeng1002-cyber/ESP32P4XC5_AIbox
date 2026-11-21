// -*- coding: utf-8 -*-
#include "home_weather.h"
#include "../desktop_services.h"
#include "desktop_home.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "home_weather";
static QueueHandle_t results;
static TaskHandle_t weather_task;

static bool parse_weather(const char *body, home_weather_t *out) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return false;
    const char *city = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "city"));
    const char *condition = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "weather"));
    const cJSON *temp = cJSON_GetObjectItemCaseSensitive(root, "temperature");
    const char *reported = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "report_time"));
    bool valid = city && *city && strlen(city) < sizeof(out->city) &&
                 condition && *condition && strlen(condition) < sizeof(out->condition) &&
                 cJSON_IsNumber(temp) && temp->valuedouble >= -100 && temp->valuedouble <= 80;
    if (valid) {
        strcpy(out->city, city);
        strcpy(out->condition, condition);
        out->temperature = (int)lround(temp->valuedouble);
        if (reported && strlen(reported) >= 16 && reported[4] == '-' && reported[7] == '-' &&
            (reported[10] == ' ' || reported[10] == 'T') && reported[13] == ':') {
            snprintf(out->report_time, sizeof(out->report_time), "%.5s %.5s", reported + 5, reported + 11);
        }
    }
    cJSON_Delete(root);
    return valid;
}

static void fetch_weather_task(void *arg) {
    (void)arg;
    enum { kBodySize = 4096 };
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        home_weather_t result = {0};
        esp_http_client_config_t config = {
            .url = DESKTOP_WEATHER_URL,
            .timeout_ms = 7000,
            .crt_bundle_attach = esp_crt_bundle_attach,
        };
        esp_http_client_handle_t client = esp_http_client_init(&config);
        if (client) {
            char *body = (char *)heap_caps_malloc(kBodySize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (body && esp_http_client_open(client, 0) == ESP_OK &&
                esp_http_client_fetch_headers(client) >= 0 &&
                esp_http_client_get_status_code(client) == 200) {
                int n = esp_http_client_read_response(client, body, kBodySize - 1);
                if (n > 0 && n <= kBodySize - 1 && esp_http_client_is_complete_data_received(client)) {
                    body[n] = '\0';
                    parse_weather(body, &result);
                }
            }
            if (body) {
                heap_caps_free(body);
            }
            if (!result.city[0]) {
                ESP_LOGW(TAG, "⚠️ 天气查询失败，HTTP 状态码 %d", esp_http_client_get_status_code(client));
            }
            esp_http_client_cleanup(client);
        }
        xQueueOverwrite(results, &result);
    }
}

void home_weather_poll(bool connected, bool allow_fetch) {
    static home_weather_t last;
    static bool busy, failed, was_connected;
    static int64_t next_ms;
    int64_t now = esp_timer_get_time() / 1000;
    bool changed = connected != was_connected;
    was_connected = connected;
    home_weather_t received;
    if (results && xQueueReceive(results, &received, 0) == pdTRUE) {
        busy = false;
        failed = !received.city[0];
        if (!failed) last = received;
        next_ms = now + (failed ? 5 : 30) * 60000;
        changed = true;
    }
    if (DESKTOP_WEATHER_URL[0] && connected && allow_fetch && !busy && now >= next_ms) {
        if (!results) results = xQueueCreate(1, sizeof(home_weather_t));
        // 复用单个常驻 PSRAM 栈工作线程，避免反复创建销毁及 vTaskDeleteWithCaps 自删风险。
        if (results && !weather_task) {
            if (xTaskCreateWithCaps(fetch_weather_task, "home_weather", 10240, NULL, 3,
                                    &weather_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
                weather_task = NULL;
            }
        }
        if (results && weather_task) {
            busy = true;
            xTaskNotifyGive(weather_task);
        } else {
            ESP_LOGW(TAG, "⚠️ 天气任务创建失败，稍后重试");
            failed = true;
            changed = true;
            next_ms = now + 5 * 60000;
        }
    }
    if (changed) desktop_home_set_weather(last.city[0] ? &last : NULL, failed || !connected || !DESKTOP_WEATHER_URL[0]);
}
