// -*- coding: utf-8 -*-
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi_remote.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "nvs_flash.h"

static const char *TAG = "P4_HOST_WIFI";

static int compare_ap_by_rssi(const void *lhs, const void *rhs)
{
    const wifi_ap_record_t *a = (const wifi_ap_record_t *)lhs;
    const wifi_ap_record_t *b = (const wifi_ap_record_t *)rhs;

    return b->rssi - a->rssi;
}

static bool same_ssid(const wifi_ap_record_t *a, const wifi_ap_record_t *b)
{
    return strncmp((const char *)a->ssid, (const char *)b->ssid, sizeof(a->ssid)) == 0;
}

static bool ssid_already_seen(const wifi_ap_record_t *records, size_t count, const wifi_ap_record_t *candidate)
{
    for (size_t i = 0; i < count; i++) {
        if (same_ssid(&records[i], candidate)) {
            return true;
        }
    }

    return false;
}

static const char *auth_mode_name(wifi_auth_mode_t mode)
{
    switch (mode) {
    case WIFI_AUTH_OPEN:
        return "OPEN";
    case WIFI_AUTH_WEP:
        return "WEP";
    case WIFI_AUTH_WPA_PSK:
        return "WPA";
    case WIFI_AUTH_WPA2_PSK:
        return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK:
        return "WPA/WPA2";
    case WIFI_AUTH_WPA2_ENTERPRISE:
        return "WPA2-ENT";
    case WIFI_AUTH_WPA3_PSK:
        return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK:
        return "WPA2/WPA3";
    case WIFI_AUTH_WAPI_PSK:
        return "WAPI";
    case WIFI_AUTH_OWE:
        return "OWE";
    default:
        return "UNKNOWN";
    }
}

static void print_scan_results(void)
{
    uint16_t ap_count = 0;
    esp_err_t err = esp_wifi_remote_scan_get_ap_num(&ap_count);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "获取扫描到的 AP 数量失败：%s", esp_err_to_name(err));
        return;
    }

    if (ap_count == 0) {
        ESP_LOGW(TAG, "本次扫描没有发现 WiFi 热点");
        return;
    }

    uint16_t max_records = ap_count;
    if (max_records > CONFIG_P4_HOSTED_WIFI_SCAN_MAX_APS) {
        max_records = CONFIG_P4_HOSTED_WIFI_SCAN_MAX_APS;
    }

    wifi_ap_record_t *records = calloc(max_records, sizeof(wifi_ap_record_t));
    if (records == NULL) {
        ESP_LOGE(TAG, "申请 AP 结果缓冲失败：数量=%u", max_records);
        return;
    }

    uint16_t fetched = max_records;
    err = esp_wifi_remote_scan_get_ap_records(&fetched, records);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "读取 AP 扫描结果失败：%s", esp_err_to_name(err));
        free(records);
        return;
    }

    qsort(records, fetched, sizeof(wifi_ap_record_t), compare_ap_by_rssi);

    ESP_LOGI(TAG, "扫描完成：共发现 %u 个热点，最多显示 %u 个，按 RSSI 从强到弱排序", ap_count, fetched);
    ESP_LOGI(TAG, "%-32s  %5s  %4s  %-9s  %s", "SSID", "RSSI", "CH", "AUTH", "BSSID");

    size_t printed = 0;
    for (uint16_t i = 0; i < fetched; i++) {
        if (records[i].ssid[0] == '\0') {
            continue;
        }
        if (ssid_already_seen(records, i, &records[i])) {
            continue;
        }

        ESP_LOGI(TAG, "%-32s  %5d  %4u  %-9s  %02X:%02X:%02X:%02X:%02X:%02X",
                 (const char *)records[i].ssid,
                 records[i].rssi,
                 records[i].primary,
                 auth_mode_name(records[i].authmode),
                 records[i].bssid[0],
                 records[i].bssid[1],
                 records[i].bssid[2],
                 records[i].bssid[3],
                 records[i].bssid[4],
                 records[i].bssid[5]);
        printed++;
    }

    ESP_LOGI(TAG, "去重后显示 %u 个 SSID", (unsigned int)printed);
    free(records);
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_data;

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_SCAN_DONE) {
        ESP_LOGI(TAG, "收到 WiFi 扫描完成事件");
        print_scan_results();
        return;
    }

    ESP_LOGI(TAG, "收到 WiFi 事件：base=%s id=%ld", event_base, event_id);
}

static esp_err_t init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS 需要擦除后重新初始化：%s", esp_err_to_name(err));
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "擦除 NVS 失败");
        err = nvs_flash_init();
    }

    return err;
}

static void release_c5_boot_pin(void)
{
#if CONFIG_P4_HOSTED_C5_BOOT_RELEASE_GPIO >= 0
    gpio_num_t boot_gpio = (gpio_num_t)CONFIG_P4_HOSTED_C5_BOOT_RELEASE_GPIO;
    gpio_config_t io_conf = {
        .pin_bit_mask = 1ULL << boot_gpio,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    esp_err_t err = gpio_config(&io_conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "配置 C5 BOOT 释放脚 IO%d 失败：%s", boot_gpio, esp_err_to_name(err));
        return;
    }

    err = gpio_set_level(boot_gpio, 1);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "释放 C5 BOOT/GPIO28 失败：%s", esp_err_to_name(err));
        return;
    }

    ESP_LOGI(TAG, "已释放 C5 BOOT/GPIO28：P4 IO%d 输出高电平，后续通过 SDIO 连接 ESP-Hosted Slave", boot_gpio);
    vTaskDelay(pdMS_TO_TICKS(20));
#else
    ESP_LOGW(TAG, "未配置 C5 BOOT 释放脚；请确认 C5 GPIO28 已由硬件保持为正常启动电平");
#endif
}

// 单次尝试：失败就打印日志并返回错误，不再无限复位重连（交由 app_main 停下）。
static esp_err_t init_wifi_remote_once(const wifi_init_config_t *cfg)
{
    esp_err_t err = esp_wifi_remote_init(cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ESP-Hosted SDIO 链路初始化失败：%s", esp_err_to_name(err));
        ESP_LOGE(TAG, "已停止，不再复位重试。若是 io_reset/0x108(CRC) 类错误，重点查 CMD(IO19)/CLK(IO18)/公共地；");
        ESP_LOGE(TAG, "若是 send_op_cond/0x107(超时)，确认 C5 已作为 SDIO Slave 正常启动、BOOT/GPIO28 不为低。");
        return err;
    }
    ESP_LOGI(TAG, "ESP-Hosted SDIO 链路初始化完成");
    return ESP_OK;
}

static esp_err_t start_wifi_remote_once(void)
{
    esp_err_t err = esp_wifi_remote_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "启动 Hosted WiFi 失败：%s，已停止（不重试）", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "P4 Hosted WiFi 已启动，C5 已响应 Req_WifiStart");
    return ESP_OK;
}

static void wifi_scan_task(void *arg)
{
    (void)arg;

    while (true) {
        wifi_scan_config_t scan_config = {
            .ssid = NULL,
            .bssid = NULL,
            .channel = 0,
            .show_hidden = true,
            .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        };

        ESP_LOGI(TAG, "开始发起 WiFi 扫描");
        esp_err_t err = esp_wifi_remote_scan_start(&scan_config, false);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "发起 WiFi 扫描失败：%s", esp_err_to_name(err));
        }

        vTaskDelay(pdMS_TO_TICKS(CONFIG_P4_HOSTED_WIFI_SCAN_INTERVAL_MS));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "P4 Hosted WiFi 扫描 Host 启动，匹配 C5 ESP-Hosted 2.12.9");
    ESP_LOGI(TAG, "SDIO Host 引脚：D0=14 D1=15 D2=16 D3=17 CLK=18 CMD=19，C5 复位脚=54，C5 BOOT 释放脚=%d",
             CONFIG_P4_HOSTED_C5_BOOT_RELEASE_GPIO);

    release_c5_boot_pin();

    ESP_ERROR_CHECK(init_nvs());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    if (init_wifi_remote_once(&cfg) != ESP_OK) {
        ESP_LOGW(TAG, "SDIO 通讯未建立，程序停止（不复位、不重连）。修好硬件后重新上电即可。");
        return;
    }

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT,
                                                        WIFI_EVENT_SCAN_DONE,
                                                        wifi_event_handler,
                                                        NULL,
                                                        NULL));
    ESP_ERROR_CHECK(esp_wifi_remote_set_mode(WIFI_MODE_STA));

    if (start_wifi_remote_once() != ESP_OK) {
        ESP_LOGW(TAG, "Hosted WiFi 启动失败，程序停止。");
        return;
    }

    BaseType_t created = xTaskCreate(wifi_scan_task,
                                     "wifi_scan",
                                     8192,
                                     NULL,
                                     4,
                                     NULL);
    if (created != pdPASS) {
        ESP_LOGE(TAG, "创建 WiFi 扫描任务失败");
        return;
    }

    ESP_LOGI(TAG, "WiFi 扫描任务已启动，扫描间隔 %d ms", CONFIG_P4_HOSTED_WIFI_SCAN_INTERVAL_MS);
}
