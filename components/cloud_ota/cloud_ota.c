#include "cloud_ota.h"
#include "cloud_ota_assets_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_flash.h"
#include "esp_http_client.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "CloudOTA";

// 💾 Flash 素材版本号 NVS 持久化（cloud_ota 内部管理，对 main 透明）
#define CLOUD_OTA_NVS_NAMESPACE      "cloud_ota"
#define CLOUD_OTA_NVS_KEY_FLASH_VER  "flash_ver"

static void flash_assets_read_installed_version(char *out, size_t out_len)
{
    if (out == NULL || out_len == 0) return;
    strlcpy(out, "0.0.0", out_len);
    nvs_handle_t handle;
    if (nvs_open(CLOUD_OTA_NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    size_t len = out_len;
    nvs_get_str(handle, CLOUD_OTA_NVS_KEY_FLASH_VER, out, &len);
    nvs_close(handle);
}

static void flash_assets_write_installed_version(const char *version)
{
    if (version == NULL || version[0] == '\0') return;
    nvs_handle_t handle;
    if (nvs_open(CLOUD_OTA_NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ NVS open 失败，flash 素材版本未持久化");
        return;
    }
    nvs_set_str(handle, CLOUD_OTA_NVS_KEY_FLASH_VER, version);
    nvs_commit(handle);
    nvs_close(handle);
    ESP_LOGI(TAG, "💾 已记录 flash 素材版本: %s", version);
}

#define OTA_REQUEST_TIMEOUT_MS 15000
#define OTA_DOWNLOAD_TIMEOUT_MS 60000
#define OTA_HTTP_BUF_SIZE 4096
#define OTA_JSON_BUF_SIZE 4096

typedef struct {
    char version[32];
    char url[256];
    char sha256[65];  // 🔒 64 位 hex + 结尾 '\0'
    bool force;
    bool has_update;
} cloud_ota_firmware_info_t;

// 💾 Flash 素材升级信息（assets SPIFFS 整包刷写）
typedef struct {
    char version[32];
    char url[256];
    char sha256[65];
    bool force;
    bool has_update;
} cloud_ota_flash_assets_info_t;

static cloud_ota_config_t s_cloud_ota_config = {0};
static bool s_cloud_ota_initialized = false;

// 📣 向 app 层派发 OTA 事件（驱动 UI 进度显示）；callback 未注册时静默
static void emit_event(cloud_ota_event_t event,
                       const char *from_ver,
                       const char *to_ver,
                       uint8_t percent,
                       int seconds)
{
    if (s_cloud_ota_config.event_cb == NULL) {
        return;
    }
    cloud_ota_event_data_t data = {
        .event = event,
        .from_version = from_ver,
        .to_version = to_ver,
        .percent = percent,
        .seconds = seconds,
    };
    s_cloud_ota_config.event_cb(&data);
}

static void format_mac_string(const uint8_t mac[6], char *out, size_t out_len)
{
    snprintf(out, out_len, "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static const char *get_running_version(void)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    if (desc == NULL || desc->version[0] == '\0') {
        return "0.0.0";
    }
    return desc->version;
}

static int parse_version_part(const char **cursor)
{
    int value = 0;
    while (**cursor >= '0' && **cursor <= '9') {
        value = value * 10 + (**cursor - '0');
        (*cursor)++;
    }
    if (**cursor == '.') {
        (*cursor)++;
    }
    return value;
}

static int compare_versions(const char *lhs, const char *rhs)
{
    const char *l = lhs != NULL ? lhs : "";
    const char *r = rhs != NULL ? rhs : "";

    while (*l != '\0' || *r != '\0') {
        int lv = parse_version_part(&l);
        int rv = parse_version_part(&r);
        if (lv != rv) {
            return (lv > rv) ? 1 : -1;
        }
    }
    return 0;
}

// 💾 解析 flash_assets 节（cJSON root 已存在）
static void parse_flash_assets_section(cJSON *root, cloud_ota_flash_assets_info_t *info)
{
    cJSON *fa = cJSON_GetObjectItemCaseSensitive(root, "flash_assets");
    if (!cJSON_IsObject(fa)) {
        return;
    }
    cJSON *version = cJSON_GetObjectItemCaseSensitive(fa, "version");
    cJSON *url = cJSON_GetObjectItemCaseSensitive(fa, "url");
    cJSON *force = cJSON_GetObjectItemCaseSensitive(fa, "force");
    cJSON *sha256 = cJSON_GetObjectItemCaseSensitive(fa, "sha256");

    if (!cJSON_IsString(version) || !cJSON_IsString(url)) {
        ESP_LOGW(TAG, "⚠️ flash_assets payload missing version/url，跳过");
        return;
    }
    strlcpy(info->version, version->valuestring, sizeof(info->version));
    strlcpy(info->url, url->valuestring, sizeof(info->url));
    info->force = cJSON_IsNumber(force) && force->valueint == 1;
    info->sha256[0] = '\0';
    if (cJSON_IsString(sha256) && sha256->valuestring != NULL) {
        strlcpy(info->sha256, sha256->valuestring, sizeof(info->sha256));
    }
    info->has_update = true;
}

static esp_err_t parse_check_response(const char *json_text,
                                      cloud_ota_firmware_info_t *firmware,
                                      cloud_ota_flash_assets_info_t *flash_assets)
{
    cJSON *root = cJSON_Parse(json_text);
    if (root == NULL) {
        // 🔍 打印原始响应方便定位服务端 / 分块传输问题
        ESP_LOGE(TAG, "❌ Parse OTA JSON failed, raw=%s", json_text ? json_text : "(null)");
        return ESP_FAIL;
    }

    // 💾 先解析 flash_assets（独立于 firmware；服务端可能只下发其中一项）
    if (flash_assets != NULL) {
        parse_flash_assets_section(root, flash_assets);
    }

    cJSON *fw = cJSON_GetObjectItemCaseSensitive(root, "firmware");
    if (!cJSON_IsObject(fw)) {
        cJSON_Delete(root);
        return ESP_OK;
    }

    cJSON *version = cJSON_GetObjectItemCaseSensitive(fw, "version");
    cJSON *url = cJSON_GetObjectItemCaseSensitive(fw, "url");
    cJSON *force = cJSON_GetObjectItemCaseSensitive(fw, "force");
    cJSON *sha256 = cJSON_GetObjectItemCaseSensitive(fw, "sha256");

    if (!cJSON_IsString(version) || !cJSON_IsString(url)) {
        cJSON_Delete(root);
        ESP_LOGE(TAG, "OTA firmware payload missing version/url");
        return ESP_FAIL;
    }

    strlcpy(firmware->version, version->valuestring, sizeof(firmware->version));
    strlcpy(firmware->url, url->valuestring, sizeof(firmware->url));
    firmware->force = cJSON_IsNumber(force) && force->valueint == 1;
    firmware->sha256[0] = '\0';
    if (cJSON_IsString(sha256) && sha256->valuestring != NULL) {
        strlcpy(firmware->sha256, sha256->valuestring, sizeof(firmware->sha256));
    }
    firmware->has_update = true;

    cJSON_Delete(root);
    return ESP_OK;
}

static esp_err_t cloud_ota_check(cloud_ota_firmware_info_t *firmware,
                                 cloud_ota_assets_info_t *assets_info,
                                 cloud_ota_flash_assets_info_t *flash_assets_info,
                                 const uint8_t device_mac[6])
{
    char check_url[256];
    char mac_str[18];
    char user_agent[96];
    char body[768];
    char response[OTA_JSON_BUF_SIZE];
    char assets_ver[32] = "0.0.0";
    char flash_assets_ver[32] = "0.0.0";
    uint32_t flash_size = 0;
    const char *version = get_running_version();

    snprintf(check_url, sizeof(check_url), "%s/api/v1/ota/", s_cloud_ota_config.server_base_url);
    format_mac_string(device_mac, mac_str, sizeof(mac_str));
    esp_flash_get_size(NULL, &flash_size);

    // 🗂️ 若 SD 素材 OTA 已初始化，带上当前已安装版本供服务端对比
    const bool has_assets = cloud_ota_assets_is_initialized();
    if (has_assets) {
        cloud_ota_assets_read_installed_version(assets_ver, sizeof(assets_ver));
    }
    // 💾 若 flash 素材 apply 回调已注册，带上当前已安装版本
    const bool has_flash_assets = (s_cloud_ota_config.flash_assets_apply_cb != NULL);
    if (has_flash_assets) {
        flash_assets_read_installed_version(flash_assets_ver, sizeof(flash_assets_ver));
    }

    snprintf(user_agent, sizeof(user_agent), "%s/%s", s_cloud_ota_config.board_type, version);
    snprintf(
        body,
        sizeof(body),
        "{"
        "\"chip_model_name\":\"%s\","
        "\"flash_size\":%" PRIu32 ","
        "\"board\":{\"type\":\"%s\",\"name\":\"%s\"},"
        "\"application\":{\"version\":\"%s\",\"idf_version\":\"%s\"}%s%s%s%s%s%s"
        "}",
        CONFIG_IDF_TARGET,
        flash_size,
        s_cloud_ota_config.board_type,
        s_cloud_ota_config.board_name,
        version,
        esp_get_idf_version(),
        has_assets ? ",\"assets_version\":\"" : "",
        has_assets ? assets_ver : "",
        has_assets ? "\"" : "",
        has_flash_assets ? ",\"flash_assets_version\":\"" : "",
        has_flash_assets ? flash_assets_ver : "",
        has_flash_assets ? "\"" : ""
    );

    esp_http_client_config_t config = {
        .url = check_url,
        .timeout_ms = OTA_REQUEST_TIMEOUT_MS,
        .buffer_size = OTA_HTTP_BUF_SIZE,
        .buffer_size_tx = OTA_HTTP_BUF_SIZE,
        .method = HTTP_METHOD_POST,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Device-Id", mac_str);
    esp_http_client_set_header(client, "User-Agent", user_agent);

    ESP_LOGI(TAG, "🔄 Checking OTA: %s (%s)", check_url, user_agent);

    // 🔧 手动模式：open → write → fetch_headers → read
    //   原因：esp_http_client_perform() 对分块传输会在内部读取并丢弃 body（无事件回调时），
    //   导致 esp_http_client_read_response() 读到空串，cJSON 解析失败。
    int body_len = (int)strlen(body);
    esp_err_t err = esp_http_client_open(client, body_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "❌ Open OTA check failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return err;
    }

    int write_len = esp_http_client_write(client, body, body_len);
    if (write_len != body_len) {
        ESP_LOGE(TAG, "❌ POST body incomplete: %d/%d", write_len, body_len);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    int content_len = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300) {
        ESP_LOGE(TAG, "❌ OTA check HTTP status: %d", status);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "📥 OTA headers fetched: content_length=%d", content_len);

    int total = 0;
    while (total < (int)sizeof(response) - 1) {
        int read_len = esp_http_client_read(client, response + total, (int)sizeof(response) - 1 - total);
        if (read_len < 0) {
            ESP_LOGE(TAG, "❌ Read OTA response failed");
            err = ESP_FAIL;
            break;
        }
        if (read_len == 0) {
            if (esp_http_client_is_complete_data_received(client)) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        total += read_len;
    }
    response[total] = '\0';

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK) {
        return err;
    }

    ESP_LOGI(TAG, "📥 OTA response body (%d bytes): %s", total, response);

    // 🗂️ 顺便解析 assets 字段（若未初始化素材模块则 has_update=false，忽略）
    if (assets_info != NULL) {
        memset(assets_info, 0, sizeof(*assets_info));
        if (has_assets) {
            cloud_ota_assets_parse_from_json(response, assets_info);
        }
    }

    if (flash_assets_info != NULL) {
        memset(flash_assets_info, 0, sizeof(*flash_assets_info));
    }
    return parse_check_response(response, firmware, has_flash_assets ? flash_assets_info : NULL);
}

static void sha256_to_hex(const uint8_t digest[32], char hex_out[65])
{
    static const char hex_chars[] = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) {
        hex_out[i * 2]     = hex_chars[(digest[i] >> 4) & 0x0F];
        hex_out[i * 2 + 1] = hex_chars[digest[i] & 0x0F];
    }
    hex_out[64] = '\0';
}

static esp_err_t cloud_ota_download_and_apply(const char *url, const char *expected_sha256)
{
    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = OTA_DOWNLOAD_TIMEOUT_MS,
        .buffer_size = OTA_HTTP_BUF_SIZE,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Open OTA firmware failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return err;
    }

    int content_length = esp_http_client_fetch_headers(client);
    if (content_length < 0) {
        ESP_LOGE(TAG, "Fetch OTA headers failed");
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "📥 固件总大小: %d bytes", content_length);

    const esp_partition_t *update_partition = esp_ota_get_next_update_partition(NULL);
    if (update_partition == NULL) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    esp_ota_handle_t ota_handle = 0;
    err = esp_ota_begin(update_partition, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return err;
    }

    uint8_t *buffer = malloc(OTA_HTTP_BUF_SIZE);
    if (buffer == NULL) {
        esp_ota_abort(ota_handle);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_ERR_NO_MEM;
    }

    // 🔒 流式 SHA-256：边下载边算，避免二次读 flash
    const bool verify_sha256 = (expected_sha256 != NULL && expected_sha256[0] != '\0');
    mbedtls_sha256_context sha_ctx;
    mbedtls_sha256_init(&sha_ctx);
    if (verify_sha256) {
        if (mbedtls_sha256_starts(&sha_ctx, 0) != 0) {
            ESP_LOGE(TAG, "❌ SHA-256 上下文初始化失败");
            err = ESP_FAIL;
        }
    }

    int total = 0;
    int last_percent = -1;  // 📊 节流 UI：整数百分比变化时才上报
    while (err == ESP_OK) {
        int read_len = esp_http_client_read(client, (char *)buffer, OTA_HTTP_BUF_SIZE);
        if (read_len < 0) {
            err = ESP_FAIL;
            ESP_LOGE(TAG, "Read OTA firmware stream failed");
            break;
        }
        if (read_len == 0) {
            if (esp_http_client_is_complete_data_received(client)) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        err = esp_ota_write(ota_handle, buffer, read_len);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
            break;
        }
        if (verify_sha256 && mbedtls_sha256_update(&sha_ctx, buffer, read_len) != 0) {
            ESP_LOGE(TAG, "❌ SHA-256 增量计算失败");
            err = ESP_FAIL;
            break;
        }
        total += read_len;

        // 📊 下载进度（仅在已知 content_length 时上报）
        if (content_length > 0) {
            int percent = (int)((int64_t)total * 100 / content_length);
            if (percent > 100) percent = 100;
            if (percent != last_percent) {
                last_percent = percent;
                emit_event(CLOUD_OTA_EVENT_DOWNLOAD_PROGRESS, NULL, NULL, (uint8_t)percent, 0);
                // 📥 每 10% 打印一次进度日志
                if (percent % 10 == 0 || percent == 1) {
                    ESP_LOGI(TAG, "📥 下载进度：%d%% (%d / %d bytes)",
                             percent, total, content_length);
                }
            }
        }
    }

    free(buffer);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    // 🔒 下载完成，进入校验阶段；提前通知 UI 切"校验中"状态
    if (err == ESP_OK && verify_sha256) {
        emit_event(CLOUD_OTA_EVENT_VERIFY_START, NULL, NULL, 100, 0);
    }

    // 🔒 校验 SHA-256：不匹配则放弃，不切换启动分区
    if (err == ESP_OK && verify_sha256) {
        uint8_t digest[32] = {0};
        char actual_hex[65] = {0};
        if (mbedtls_sha256_finish(&sha_ctx, digest) != 0) {
            ESP_LOGE(TAG, "❌ SHA-256 finish 失败");
            err = ESP_FAIL;
        } else {
            sha256_to_hex(digest, actual_hex);
            if (strcasecmp(actual_hex, expected_sha256) != 0) {
                ESP_LOGE(TAG, "❌ SHA-256 不匹配：expected=%s actual=%s",
                         expected_sha256, actual_hex);
                err = ESP_ERR_INVALID_CRC;
                emit_event(CLOUD_OTA_EVENT_VERIFY_FAIL, NULL, NULL, 0, 0);
            } else {
                ESP_LOGI(TAG, "🔒 SHA-256 校验通过: %s", actual_hex);
                emit_event(CLOUD_OTA_EVENT_VERIFY_OK, NULL, NULL, 100, 0);
            }
        }
    } else if (err == ESP_OK) {
        // 🛡️ 未校验 SHA：下载完整即视为成功
        emit_event(CLOUD_OTA_EVENT_VERIFY_OK, NULL, NULL, 100, 0);
    }
    mbedtls_sha256_free(&sha_ctx);

    if (err != ESP_OK) {
        esp_ota_abort(ota_handle);
        if (err != ESP_ERR_INVALID_CRC) {
            emit_event(CLOUD_OTA_EVENT_DOWNLOAD_FAIL, NULL, NULL, 0, 0);
        }
        return err;
    }

    err = esp_ota_end(ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(err));
        emit_event(CLOUD_OTA_EVENT_DOWNLOAD_FAIL, NULL, NULL, 0, 0);
        return err;
    }

    err = esp_ota_set_boot_partition(update_partition);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Set boot partition failed: %s", esp_err_to_name(err));
        emit_event(CLOUD_OTA_EVENT_DOWNLOAD_FAIL, NULL, NULL, 0, 0);
        return err;
    }

    ESP_LOGI(TAG, "Main firmware downloaded: %d bytes", total);
    return ESP_OK;
}

esp_err_t cloud_ota_init(const cloud_ota_config_t *config)
{
    if (config == NULL ||
        config->server_base_url == NULL || config->server_base_url[0] == '\0' ||
        config->board_type == NULL || config->board_type[0] == '\0' ||
        config->board_name == NULL || config->board_name[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    s_cloud_ota_config = *config;
    s_cloud_ota_initialized = true;
    return ESP_OK;
}

cloud_ota_result_t cloud_ota_check_and_update(const uint8_t device_mac[6])
{
    cloud_ota_firmware_info_t firmware = {0};
    cloud_ota_assets_info_t assets_info = {0};
    cloud_ota_flash_assets_info_t flash_assets_info = {0};
    const char *current_version = get_running_version();
    bool any_updated = false;

    if (!s_cloud_ota_initialized || device_mac == NULL) {
        return CLOUD_OTA_RESULT_FAILED;
    }

    esp_err_t err = cloud_ota_check(&firmware, &assets_info, &flash_assets_info, device_mac);
    if (err != ESP_OK) {
        return CLOUD_OTA_RESULT_FAILED;
    }

    // 🚀 固件升级优先（会重启），下一次开机再处理素材
    bool firmware_will_update = firmware.has_update &&
        (firmware.force || compare_versions(current_version, firmware.version) < 0);

    if (firmware_will_update) {
        ESP_LOGI(TAG, "Applying OTA update: %s -> %s", current_version, firmware.version);
        emit_event(CLOUD_OTA_EVENT_UPDATE_FOUND, current_version, firmware.version, 0, 0);

        err = cloud_ota_download_and_apply(firmware.url, firmware.sha256);
        if (err != ESP_OK) return CLOUD_OTA_RESULT_FAILED;

        ESP_LOGI(TAG, "OTA update complete, rebooting");
        for (int i = 5; i >= 1; i--) {
            emit_event(CLOUD_OTA_EVENT_COUNTDOWN, current_version, firmware.version, 100, i);
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
        esp_restart();
        return CLOUD_OTA_RESULT_UPDATED;
    }

    // 💾 Flash 素材 OTA（写 SPIFFS assets 分区，整包刷写，不重启）
    if (s_cloud_ota_config.flash_assets_apply_cb != NULL && flash_assets_info.has_update) {
        char installed[32];
        flash_assets_read_installed_version(installed, sizeof(installed));
        if (flash_assets_info.force || compare_versions(installed, flash_assets_info.version) < 0) {
            ESP_LOGI(TAG, "💾 Flash 素材升级: %s -> %s", installed, flash_assets_info.version);
            emit_event(CLOUD_OTA_EVENT_FLASH_ASSETS_FOUND, installed, flash_assets_info.version, 0, 0);

            bool ok = s_cloud_ota_config.flash_assets_apply_cb(flash_assets_info.version,
                                                               flash_assets_info.url,
                                                               flash_assets_info.sha256);
            if (ok) {
                flash_assets_write_installed_version(flash_assets_info.version);
                ESP_LOGI(TAG, "✅ Flash 素材 OTA 完成");
                emit_event(CLOUD_OTA_EVENT_FLASH_ASSETS_DONE, installed, flash_assets_info.version, 100, 0);
                any_updated = true;
            } else {
                ESP_LOGW(TAG, "❌ Flash 素材 OTA 失败");
                emit_event(CLOUD_OTA_EVENT_FLASH_ASSETS_FAIL, installed, flash_assets_info.version, 0, 0);
            }
        } else {
            ESP_LOGI(TAG, "Flash 素材已是最新: %s", installed);
        }
    }

    // 🗂️ 无固件更新时，若服务端下发了 SD 素材更新，则执行 SD 素材 OTA
    if (cloud_ota_assets_is_initialized() && assets_info.has_update) {
        char installed[32];
        cloud_ota_assets_read_installed_version(installed, sizeof(installed));
        if (assets_info.force || compare_versions(installed, assets_info.version) < 0) {
            cloud_ota_result_t ar = cloud_ota_assets_apply(&assets_info,
                                                           s_cloud_ota_config.event_cb);
            if (ar == CLOUD_OTA_RESULT_UPDATED) {
                ESP_LOGI(TAG, "✅ SD 素材 OTA 完成");
                any_updated = true;
            } else if (ar == CLOUD_OTA_RESULT_FAILED) {
                ESP_LOGW(TAG, "⚠️ SD 素材 OTA 失败");
                return CLOUD_OTA_RESULT_FAILED;
            }
        } else {
            ESP_LOGI(TAG, "SD 素材已是最新: %s", installed);
        }
    }

    if (!firmware.has_update && !flash_assets_info.has_update && !assets_info.has_update) {
        ESP_LOGI(TAG, "OTA check complete: no update");
    }
    return any_updated ? CLOUD_OTA_RESULT_UPDATED : CLOUD_OTA_RESULT_NO_UPDATE;
}

bool cloud_ota_peek_sd_assets_update(const uint8_t device_mac[6],
                                     char *to_version_out,
                                     size_t to_version_len)
{
    if (!s_cloud_ota_initialized || device_mac == NULL) {
        return false;
    }
    if (!cloud_ota_assets_is_initialized()) {
        return false;
    }

    cloud_ota_firmware_info_t firmware = {0};
    cloud_ota_assets_info_t assets_info = {0};
    cloud_ota_flash_assets_info_t flash_assets_info = {0};

    esp_err_t err = cloud_ota_check(&firmware, &assets_info, &flash_assets_info, device_mac);
    if (err != ESP_OK) {
        return false;
    }
    if (!assets_info.has_update) {
        return false;
    }

    char installed[32];
    cloud_ota_assets_read_installed_version(installed, sizeof(installed));
    bool needs_update = assets_info.force ||
                        compare_versions(installed, assets_info.version) < 0;
    if (!needs_update) {
        return false;
    }

    if (to_version_out != NULL && to_version_len > 0) {
        strlcpy(to_version_out, assets_info.version, to_version_len);
    }
    return true;
}
