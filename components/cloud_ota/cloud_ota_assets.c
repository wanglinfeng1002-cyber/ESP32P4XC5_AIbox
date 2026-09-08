// 🗂️ 素材 OTA：SD 卡差分同步
//
// 工作流：
//   1. 🛑 on_enter()：宿主静音业务（音频 / BLE / 传感器 / 非关键 LVGL 页）
//   2. 📋 下载 manifest JSON（含全量文件清单 + 每文件 sha256 + 预编码 URL）
//   3. 📊 与本地 .ota_manifest.json 对比 → 得到 [新增 / 修改 / 删除] 三类差分
//   4. 📥 逐文件下载到 /sdcard/.ota_staging/<相对路径>，流式 SHA-256 校验
//   5. 🔄 每文件独立 apply：unlink 目标 → rename 暂存→目标（同分区 rename 原子）
//   6. 🗑️ 删除旧 manifest 中存在、新 manifest 中不存在的文件
//   7. 💾 写入新 .ota_manifest.json、存入 NVS 版本号
//   8. ✅ on_exit(success)：宿主恢复或 reboot

#include "cloud_ota_assets_internal.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "CloudOTA-Assets";

#define ASSETS_HTTP_BUF_SIZE   (32 * 1024)  // 📦 32KB 批量读 HTTP + 批量 fwrite，降低 SDMMC 命令频次
#define ASSETS_WRITE_RETRIES   5            // 🔁 单次 fwrite 失败重试次数（应对瞬时 CRC）
#define ASSETS_WRITE_RETRY_MS  150          // ⏲️ 每次 fwrite 重试间隔
#define ASSETS_HTTP_TIMEOUT_MS 60000
#define ASSETS_MANIFEST_BUF    (64 * 1024)  // 📋 最大 manifest 64KB
#define ASSETS_FILE_RETRIES    3
#define ASSETS_NVS_NAMESPACE   "ota"
#define ASSETS_NVS_KEY_VERSION "assets_ver"

static cloud_ota_assets_config_t s_cfg = {0};
static bool s_initialized = false;

// 🛡️ 素材 OTA 期间临时拉长 TWDT 超时并关闭 IDLE 监控
//    SDMMC 单命令超时 5s，老卡写大文件可能连续忙碌 → 常规 5s TWDT 会 panic
#define ASSETS_WDT_RELAX_MS   60000
#ifdef CONFIG_ESP_TASK_WDT_TIMEOUT_MS
#define ASSETS_WDT_RESTORE_MS CONFIG_ESP_TASK_WDT_TIMEOUT_MS
#elif defined(CONFIG_ESP_TASK_WDT_TIMEOUT_S)
#define ASSETS_WDT_RESTORE_MS (CONFIG_ESP_TASK_WDT_TIMEOUT_S * 1000)
#else
#define ASSETS_WDT_RESTORE_MS 5000
#endif

static bool s_wdt_relaxed = false;

static void assets_wdt_relax(void)
{
    esp_task_wdt_config_t cfg = {
        .timeout_ms = ASSETS_WDT_RELAX_MS,
        .idle_core_mask = 0,          // 🚫 暂不监控 IDLE
        .trigger_panic = false,       // ⚠️ 仅打印，不触发重启
    };
    esp_err_t err = esp_task_wdt_reconfigure(&cfg);
    if (err == ESP_OK) {
        s_wdt_relaxed = true;
        ESP_LOGI(TAG, "🛡️ TWDT 已放宽: %dms, IDLE 暂停监控", ASSETS_WDT_RELAX_MS);
    } else {
        ESP_LOGW(TAG, "⚠️ TWDT 放宽失败: %s", esp_err_to_name(err));
    }
}

static void assets_wdt_restore(void)
{
    if (!s_wdt_relaxed) return;
    esp_task_wdt_config_t cfg = {
        .timeout_ms = ASSETS_WDT_RESTORE_MS,
        .idle_core_mask =
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0
            (1 << 0)
#else
            0
#endif
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1
            | (1 << 1)
#endif
            ,
        .trigger_panic = true,
    };
    esp_task_wdt_reconfigure(&cfg);
    s_wdt_relaxed = false;
    ESP_LOGI(TAG, "🛡️ TWDT 已恢复默认配置");
}

static const char *cfg_sdcard_root(void)    { return s_cfg.sdcard_root    ? s_cfg.sdcard_root    : "/sdcard"; }
static const char *cfg_manifest_path(void)  { return s_cfg.manifest_path  ? s_cfg.manifest_path  : "/sdcard/.ota_manifest.json"; }
static const char *cfg_staging_dir(void)    { return s_cfg.staging_dir    ? s_cfg.staging_dir    : "/sdcard/.ota_staging"; }

// ─────────────────────────────────────────────────────────────
// 🔧 工具函数
// ─────────────────────────────────────────────────────────────

void cloud_ota_assets_emit(cloud_ota_event_cb_t cb, cloud_ota_event_t evt,
                           const char *from, const char *to,
                           uint8_t percent, int seconds)
{
    if (cb == NULL) return;
    cloud_ota_event_data_t d = {
        .event = evt, .from_version = from, .to_version = to,
        .percent = percent, .seconds = seconds,
    };
    cb(&d);
}

// 🛡️ 校验 manifest 中声明的相对路径，拒绝任何可能逃出资源根目录的形式
//   拒绝规则：
//     • 空串 / 超长（>200 字符，给后续拼接留余量）
//     • 绝对路径（以 / 或 \ 开头）
//     • 包含反斜杠（Windows 风格可能绕过 / 过滤）
//     • 以 "../" 开头，或路径中含有 "/../" 、以 "/.."结尾
//     • 单独一个 ".."
//     • 控制字符（<0x20）
static bool assets_path_is_safe(const char *path)
{
    if (path == NULL) return false;
    size_t n = strlen(path);
    if (n == 0 || n > 200) return false;

    // 🚫 绝对路径或反斜杠
    if (path[0] == '/' || path[0] == '\\') return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)path[i];
        if (c < 0x20) return false;        // 🚫 控制字符
        if (c == '\\') return false;       // 🚫 Windows 反斜杠
    }

    // 🚫 整串 == ".."
    if (strcmp(path, "..") == 0) return false;
    // 🚫 "../" 开头
    if (n >= 3 && path[0] == '.' && path[1] == '.' && path[2] == '/') return false;
    // 🚫 路径中含 "/../"
    if (strstr(path, "/../") != NULL) return false;
    // 🚫 以 "/.." 结尾
    if (n >= 3 && strcmp(path + n - 3, "/..") == 0) return false;

    return true;
}

// 📁 确保 path 的父目录存在（递归 mkdir）
static esp_err_t ensure_parent_dir(const char *path)
{
    char tmp[256];
    strlcpy(tmp, path, sizeof(tmp));
    char *slash = strrchr(tmp, '/');
    if (slash == NULL || slash == tmp) return ESP_OK;
    *slash = '\0';

    // 🔁 从根开始逐段创建
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0777) != 0 && errno != EEXIST) {
                ESP_LOGW(TAG, "⚠️ mkdir %s 失败: errno=%d", tmp, errno);
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, 0777) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "⚠️ mkdir %s 失败: errno=%d", tmp, errno);
        return ESP_FAIL;
    }
    return ESP_OK;
}

// 🗑️ 递归删除目录
static void rmdir_recursive(const char *path)
{
    DIR *dir = opendir(path);
    if (dir == NULL) {
        unlink(path);  // 非目录直接 unlink
        return;
    }
    struct dirent *ent;
    char child[512];
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
        struct stat st;
        if (stat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
            rmdir_recursive(child);
        } else {
            unlink(child);
        }
    }
    closedir(dir);
    rmdir(path);
}

// 🔗 从 manifest_url 抽取 scheme://host[:port]，拼接到相对 URL 前面
//    file_url 形如 "/api/v1/ota/..." 时，用 base "http://host" 拼成绝对 URL；
//    file_url 已是绝对 URL 时直接拷贝。
static void resolve_file_url(const char *base_absolute, const char *file_url,
                             char *out, size_t out_len)
{
    if (file_url == NULL || out == NULL || out_len == 0) return;
    if (strncmp(file_url, "http://", 7) == 0 || strncmp(file_url, "https://", 8) == 0) {
        strlcpy(out, file_url, out_len);
        return;
    }
    // 从 base_absolute 中截取 scheme+authority（到第 3 个 '/' 之前）
    size_t base_len = 0;
    int slash_cnt = 0;
    for (size_t i = 0; base_absolute[i]; ++i) {
        if (base_absolute[i] == '/') {
            slash_cnt++;
            if (slash_cnt == 3) {
                base_len = i;
                break;
            }
        }
    }
    if (base_len == 0) base_len = strlen(base_absolute);
    if (base_len >= out_len) base_len = out_len - 1;
    memcpy(out, base_absolute, base_len);
    out[base_len] = '\0';
    strlcat(out, file_url, out_len);
}

// 💾 带重试的 fwrite：应对 SDMMC 瞬时 CRC / 忙碌导致的写失败。
//    失败时 clearerr + fseek 回到当前位置再重试，避免 stdio 粘滞错误状态。
static esp_err_t robust_fwrite(FILE *fp, const uint8_t *data, size_t len)
{
    size_t done = 0;
    while (done < len) {
        size_t want = len - done;
        size_t w = fwrite(data + done, 1, want, fp);
        if (w == want) {
            done += w;
            continue;
        }
        // 🚨 部分写 / 失败：清错误标志，重试
        int saved = errno;
        ESP_LOGW(TAG, "⚠️ fwrite 部分失败 (want=%u got=%u errno=%d)，重试",
                 (unsigned)want, (unsigned)w, saved);
        done += w;
        for (int attempt = 1; attempt <= ASSETS_WRITE_RETRIES; ++attempt) {
            vTaskDelay(pdMS_TO_TICKS(ASSETS_WRITE_RETRY_MS));
            clearerr(fp);
            size_t w2 = fwrite(data + done, 1, len - done, fp);
            if (w2 == len - done) {
                return ESP_OK;
            }
            done += w2;
            if (done == len) return ESP_OK;
            ESP_LOGW(TAG, "⚠️ fwrite 重试 #%d 仍部分失败 (剩余=%u errno=%d)",
                     attempt, (unsigned)(len - done), errno);
        }
        return ESP_FAIL;
    }
    return ESP_OK;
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

// ─────────────────────────────────────────────────────────────
// 🔢 NVS 版本读写
// ─────────────────────────────────────────────────────────────

void cloud_ota_assets_read_installed_version(char *out, size_t out_len)
{
    if (out == NULL || out_len == 0) return;
    strlcpy(out, "0.0.0", out_len);

    // 🛡️ 清单不存在视为未安装：避免换卡/格式化后 NVS 版本与实际 SD 不一致
    if (s_initialized) {
        struct stat st;
        if (stat(cfg_manifest_path(), &st) != 0) {
            ESP_LOGW(TAG, "⚠️ 未找到清单文件，回退到 0.0.0 触发重新同步");
            return;
        }
    }

    nvs_handle_t h;
    if (nvs_open(ASSETS_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return;
    size_t len = out_len;
    if (nvs_get_str(h, ASSETS_NVS_KEY_VERSION, out, &len) != ESP_OK) {
        strlcpy(out, "0.0.0", out_len);
    }
    nvs_close(h);
}

void cloud_ota_assets_get_version(char *out, size_t out_len)
{
    cloud_ota_assets_read_installed_version(out, out_len);
}

static void save_version_to_nvs(const char *version)
{
    nvs_handle_t h;
    if (nvs_open(ASSETS_NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "❌ NVS 打开失败");
        return;
    }
    if (nvs_set_str(h, ASSETS_NVS_KEY_VERSION, version) == ESP_OK) {
        nvs_commit(h);
        ESP_LOGI(TAG, "💾 素材版本已保存: %s", version);
    }
    nvs_close(h);
}

// ─────────────────────────────────────────────────────────────
// 📋 服务端 assets 字段解析
// ─────────────────────────────────────────────────────────────

esp_err_t cloud_ota_assets_parse_from_json(const char *json_text,
                                           cloud_ota_assets_info_t *info)
{
    if (json_text == NULL || info == NULL) return ESP_ERR_INVALID_ARG;
    memset(info, 0, sizeof(*info));

    cJSON *root = cJSON_Parse(json_text);
    if (root == NULL) return ESP_FAIL;

    cJSON *assets = cJSON_GetObjectItemCaseSensitive(root, "assets");
    if (!cJSON_IsObject(assets)) {
        cJSON_Delete(root);
        return ESP_OK;  // ℹ️ 没有素材更新字段 → 非错误
    }

    cJSON *version = cJSON_GetObjectItemCaseSensitive(assets, "version");
    // 🔗 manifest_url 为 v2（SD 差分）主字段；v1（分区 .bin）只会带 url + sha256
    cJSON *manifest_url = cJSON_GetObjectItemCaseSensitive(assets, "manifest_url");
    cJSON *sha256 = cJSON_GetObjectItemCaseSensitive(assets, "sha256");
    cJSON *url = manifest_url;
    if (!cJSON_IsString(url)) {
        // ⚠️ v1 分区模式（有 sha256、无 manifest_url）：本设备不支持分区刷写素材，跳过
        if (cJSON_IsString(sha256)) {
            ESP_LOGW(TAG, "ℹ️ 检测到 v1 分区素材包，本设备仅支持 SD 差分模式，忽略");
            cJSON_Delete(root);
            return ESP_OK;
        }
        url = cJSON_GetObjectItemCaseSensitive(assets, "url");
    }
    cJSON *force = cJSON_GetObjectItemCaseSensitive(assets, "force");

    if (!cJSON_IsString(version) || !cJSON_IsString(url)) {
        cJSON_Delete(root);
        ESP_LOGW(TAG, "⚠️ assets 字段缺 version/url");
        return ESP_FAIL;
    }

    strlcpy(info->version, version->valuestring, sizeof(info->version));
    strlcpy(info->manifest_url, url->valuestring, sizeof(info->manifest_url));
    info->force = cJSON_IsNumber(force) && force->valueint == 1;
    info->has_update = true;

    cJSON_Delete(root);
    return ESP_OK;
}

// ─────────────────────────────────────────────────────────────
// 🌐 HTTP GET 到内存缓冲
// ─────────────────────────────────────────────────────────────

static esp_err_t http_get_to_buffer(const char *url, char *buf, size_t buf_size, int *out_len)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = ASSETS_HTTP_TIMEOUT_MS,
        .buffer_size = ASSETS_HTTP_BUF_SIZE,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) return ESP_ERR_NO_MEM;

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        esp_http_client_cleanup(client);
        return err;
    }

    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300) {
        ESP_LOGE(TAG, "❌ HTTP %d: %s", status, url);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    int total = 0;
    while (total < (int)buf_size - 1) {
        int r = esp_http_client_read(client, buf + total, (int)buf_size - 1 - total);
        if (r < 0) { err = ESP_FAIL; break; }
        if (r == 0) {
            if (esp_http_client_is_complete_data_received(client)) break;
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        total += r;
    }
    buf[total] = '\0';
    if (out_len) *out_len = total;

    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return err;
}

// ─────────────────────────────────────────────────────────────
// 📥 HTTP GET 流式写入文件 + 计算 SHA-256
// ─────────────────────────────────────────────────────────────

static esp_err_t http_download_to_file(const char *url, const char *local_path,
                                       int expected_size, const char *expected_sha256,
                                       cloud_ota_event_cb_t event_cb,
                                       int total_bytes_base, int total_bytes_all)
{
    if (ensure_parent_dir(local_path) != ESP_OK) {
        ESP_LOGE(TAG, "❌ 创建父目录失败: %s", local_path);
        return ESP_FAIL;
    }

    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = ASSETS_HTTP_TIMEOUT_MS,
        .buffer_size = ASSETS_HTTP_BUF_SIZE,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) return ESP_ERR_NO_MEM;

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        esp_http_client_cleanup(client);
        return err;
    }

    int content_length = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300) {
        ESP_LOGE(TAG, "❌ HTTP %d: %s", status, url);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    // 🔁 SDMMC 首写偶发超时，fopen(wb) 带重试
    FILE *fp = NULL;
    for (int attempt = 0; attempt < 3; attempt++) {
        fp = fopen(local_path, "wb");
        if (fp != NULL) break;
        ESP_LOGW(TAG, "⚠️ fopen %s 失败 (#%d, errno=%d)，200ms 后重试",
                 local_path, attempt + 1, errno);
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    if (fp == NULL) {
        ESP_LOGE(TAG, "❌ 打开暂存文件失败: %s (errno=%d)", local_path, errno);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    // 💾 HTTP 接收缓冲：优先放内部 RAM（SDMMC DMA 友好）；不够再退 SPIRAM
    uint8_t *buf = heap_caps_malloc(ASSETS_HTTP_BUF_SIZE, MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = malloc(ASSETS_HTTP_BUF_SIZE);
    }
    if (buf == NULL) {
        fclose(fp);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_ERR_NO_MEM;
    }

    // 📦 给 stdio 层装一个 32KB 自有缓冲，让 FATFS 收到整块写入，提高 SDMMC 吞吐
    setvbuf(fp, NULL, _IOFBF, ASSETS_HTTP_BUF_SIZE);

    mbedtls_sha256_context sha_ctx;
    mbedtls_sha256_init(&sha_ctx);
    mbedtls_sha256_starts(&sha_ctx, 0);

    int written = 0;
    int last_total_pct = -1;
    while (err == ESP_OK) {
        int r = esp_http_client_read(client, (char *)buf, ASSETS_HTTP_BUF_SIZE);
        if (r < 0) { err = ESP_FAIL; break; }
        if (r == 0) {
            if (esp_http_client_is_complete_data_received(client)) break;
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (robust_fwrite(fp, buf, (size_t)r) != ESP_OK) {
            ESP_LOGE(TAG, "❌ 写入 SD 卡失败: errno=%d", errno);
            err = ESP_FAIL;
            break;
        }
        mbedtls_sha256_update(&sha_ctx, buf, r);
        written += r;

        // 📊 上报整体进度
        if (total_bytes_all > 0 && event_cb != NULL) {
            int pct = (int)((int64_t)(total_bytes_base + written) * 100 / total_bytes_all);
            if (pct > 100) pct = 100;
            if (pct != last_total_pct) {
                last_total_pct = pct;
                cloud_ota_assets_emit(event_cb, CLOUD_OTA_EVENT_ASSETS_TOTAL_PROGRESS,
                                      NULL, NULL, (uint8_t)pct, 0);
            }
        }

        // 🧵 让出 CPU 给 IDLE / LVGL / WiFi，避免 WDT
        vTaskDelay(1);
    }

    // 💾 确保 stdio 缓冲落到 FATFS，并尽可能 flush 到 SD 物理卡
    if (err == ESP_OK) {
        if (fflush(fp) != 0) {
            ESP_LOGW(TAG, "⚠️ fflush 失败: errno=%d", errno);
            err = ESP_FAIL;
        } else {
            int fd = fileno(fp);
            if (fd >= 0 && fsync(fd) != 0) {
                ESP_LOGW(TAG, "⚠️ fsync 失败: errno=%d", errno);
            }
        }
    }

    free(buf);
    fclose(fp);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK) {
        mbedtls_sha256_free(&sha_ctx);
        unlink(local_path);
        return err;
    }

    // 🔒 大小校验
    if (expected_size > 0 && written != expected_size) {
        ESP_LOGE(TAG, "❌ 文件大小不匹配: got=%d expected=%d", written, expected_size);
        mbedtls_sha256_free(&sha_ctx);
        unlink(local_path);
        return ESP_FAIL;
    }
    (void)content_length;

    // 🔒 SHA-256 校验
    if (expected_sha256 != NULL && expected_sha256[0] != '\0') {
        uint8_t digest[32];
        char hex[65];
        mbedtls_sha256_finish(&sha_ctx, digest);
        sha256_to_hex(digest, hex);
        if (strcasecmp(hex, expected_sha256) != 0) {
            ESP_LOGE(TAG, "❌ SHA-256 不匹配: got=%s expected=%s", hex, expected_sha256);
            mbedtls_sha256_free(&sha_ctx);
            unlink(local_path);
            return ESP_ERR_INVALID_CRC;
        }
    }
    mbedtls_sha256_free(&sha_ctx);
    return ESP_OK;
}

// ─────────────────────────────────────────────────────────────
// 📋 本地 manifest 加载：返回 cJSON*（调用方负责 Delete）
// ─────────────────────────────────────────────────────────────

static cJSON *load_local_manifest(void)
{
    const char *path = cfg_manifest_path();
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) return NULL;
    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (size <= 0 || size > ASSETS_MANIFEST_BUF) {
        fclose(fp);
        return NULL;
    }
    char *buf = malloc(size + 1);
    if (buf == NULL) {
        fclose(fp);
        return NULL;
    }
    size_t rd = fread(buf, 1, size, fp);
    buf[rd] = '\0';
    fclose(fp);
    cJSON *root = cJSON_Parse(buf);
    free(buf);
    return root;
}

static esp_err_t save_local_manifest(const char *json_text)
{
    const char *path = cfg_manifest_path();
    char tmp_path[320];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);

    FILE *fp = fopen(tmp_path, "wb");
    if (fp == NULL) return ESP_FAIL;
    size_t len = strlen(json_text);
    if (fwrite(json_text, 1, len, fp) != len) {
        fclose(fp);
        unlink(tmp_path);
        return ESP_FAIL;
    }
    fclose(fp);

    // 🔄 原子替换：unlink 旧，rename 新
    unlink(path);
    if (rename(tmp_path, path) != 0) {
        ESP_LOGE(TAG, "❌ 清单 rename 失败: errno=%d", errno);
        return ESP_FAIL;
    }
    return ESP_OK;
}

// ─────────────────────────────────────────────────────────────
// 🔍 在 files 数组中按 path 查找元素，返回 sha256（否则 NULL）
// ─────────────────────────────────────────────────────────────

static const char *find_sha256_in_files(cJSON *files, const char *path)
{
    if (!cJSON_IsArray(files)) return NULL;
    cJSON *it;
    cJSON_ArrayForEach(it, files) {
        cJSON *p = cJSON_GetObjectItemCaseSensitive(it, "path");
        cJSON *s = cJSON_GetObjectItemCaseSensitive(it, "sha256");
        if (cJSON_IsString(p) && cJSON_IsString(s) &&
            strcmp(p->valuestring, path) == 0) {
            return s->valuestring;
        }
    }
    return NULL;
}

// ─────────────────────────────────────────────────────────────
// 🚀 素材 OTA 主流程
// ─────────────────────────────────────────────────────────────

cloud_ota_result_t cloud_ota_assets_apply(const cloud_ota_assets_info_t *info,
                                          cloud_ota_event_cb_t event_cb)
{
    if (!s_initialized || info == NULL || !info->has_update) {
        return CLOUD_OTA_RESULT_NO_UPDATE;
    }

    char installed[32];
    cloud_ota_assets_read_installed_version(installed, sizeof(installed));
    ESP_LOGI(TAG, "🗂️ 素材 OTA: %s -> %s (force=%d)",
             installed, info->version, info->force ? 1 : 0);

    cloud_ota_assets_emit(event_cb, CLOUD_OTA_EVENT_ASSETS_FOUND,
                          installed, info->version, 0, 0);

    // 🛑 停业务
    if (s_cfg.on_enter) s_cfg.on_enter();

    // 🛡️ 放宽 TWDT 并暂停 IDLE 监控：SDMMC 命令级阻塞不会再 panic
    assets_wdt_relax();

    cloud_ota_result_t result = CLOUD_OTA_RESULT_FAILED;
    char *manifest_text = NULL;
    cJSON *new_root = NULL;
    cJSON *old_root = NULL;

    // 📋 拉 manifest
    manifest_text = malloc(ASSETS_MANIFEST_BUF);
    if (manifest_text == NULL) goto cleanup;

    int manifest_len = 0;
    if (http_get_to_buffer(info->manifest_url, manifest_text,
                           ASSETS_MANIFEST_BUF, &manifest_len) != ESP_OK) {
        ESP_LOGE(TAG, "❌ manifest 下载失败");
        goto cleanup;
    }
    ESP_LOGI(TAG, "📋 manifest 已下载 (%d bytes)", manifest_len);
    cloud_ota_assets_emit(event_cb, CLOUD_OTA_EVENT_ASSETS_MANIFEST_OK,
                          NULL, info->version, 0, 0);

    new_root = cJSON_Parse(manifest_text);
    if (new_root == NULL) {
        ESP_LOGE(TAG, "❌ manifest JSON 解析失败");
        goto cleanup;
    }

    cJSON *new_files = cJSON_GetObjectItemCaseSensitive(new_root, "files");
    if (!cJSON_IsArray(new_files)) {
        ESP_LOGE(TAG, "❌ manifest.files 非数组");
        goto cleanup;
    }

    // 🔁 force=1 → 忽略本地 manifest，强制全量重下（便于服务端下发修复包）
    if (info->force) {
        ESP_LOGW(TAG, "⚠️ force_update=1：忽略本地 manifest，强制全量下载");
    } else {
        old_root = load_local_manifest();
    }
    cJSON *old_files = old_root ? cJSON_GetObjectItemCaseSensitive(old_root, "files") : NULL;

    // 📐 差分计划：计算需要下载的文件数与总字节
    int total_files = cJSON_GetArraySize(new_files);
    int to_download = 0;
    int to_download_bytes = 0;
    {
        cJSON *it;
        cJSON_ArrayForEach(it, new_files) {
            cJSON *p = cJSON_GetObjectItemCaseSensitive(it, "path");
            cJSON *s = cJSON_GetObjectItemCaseSensitive(it, "sha256");
            cJSON *sz = cJSON_GetObjectItemCaseSensitive(it, "size");
            if (!cJSON_IsString(p) || !cJSON_IsString(s)) continue;

            const char *old_sha = find_sha256_in_files(old_files, p->valuestring);
            if (old_sha == NULL || strcasecmp(old_sha, s->valuestring) != 0) {
                to_download++;
                if (cJSON_IsNumber(sz)) to_download_bytes += sz->valueint;
            }
        }
    }
    ESP_LOGI(TAG, "📐 差分: 共 %d 个文件，需下载 %d 个 (%d KB)",
             total_files, to_download, to_download_bytes / 1024);
    cloud_ota_assets_emit(event_cb, CLOUD_OTA_EVENT_ASSETS_PLAN,
                          NULL, info->version,
                          (uint8_t)(to_download > 255 ? 255 : to_download),
                          to_download_bytes / 1024);

    if (to_download == 0) {
        // ℹ️ 无文件需要下载：仅清理旧文件 + 写新清单
        ESP_LOGI(TAG, "ℹ️ 所有文件哈希一致，跳过下载");
    } else {
        // 🧹 清空旧 staging
        rmdir_recursive(cfg_staging_dir());

        // 🔁 SDMMC 首写偶发 CRC 超时（P4 已知：status 0x900, errno=5），重试 5 次
        bool mkdir_ok = false;
        for (int attempt = 0; attempt < 5; attempt++) {
            if (ensure_parent_dir(cfg_staging_dir()) == ESP_OK &&
                (mkdir(cfg_staging_dir(), 0777) == 0 || errno == EEXIST)) {
                mkdir_ok = true;
                break;
            }
            int saved = errno;
            ESP_LOGW(TAG, "⚠️ 创建 staging 目录失败 (#%d, errno=%d)，200ms 后重试",
                     attempt + 1, saved);
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        if (!mkdir_ok) {
            ESP_LOGE(TAG, "❌ 创建 staging 目录失败（重试 5 次）: errno=%d", errno);
            goto cleanup;
        }

        // 📥 逐文件下载到 staging
        int file_idx = 0;
        int bytes_done = 0;
        cJSON *it;
        cJSON_ArrayForEach(it, new_files) {
            cJSON *p = cJSON_GetObjectItemCaseSensitive(it, "path");
            cJSON *u = cJSON_GetObjectItemCaseSensitive(it, "url");
            cJSON *s = cJSON_GetObjectItemCaseSensitive(it, "sha256");
            cJSON *sz = cJSON_GetObjectItemCaseSensitive(it, "size");
            if (!cJSON_IsString(p) || !cJSON_IsString(u) || !cJSON_IsString(s)) continue;

            // 🛡️ 路径安全校验：拒绝 ../、绝对路径、反斜杠、控制字符等越界形式
            if (!assets_path_is_safe(p->valuestring)) {
                ESP_LOGE(TAG, "❌ manifest 路径非法，已拒绝: %s", p->valuestring);
                goto cleanup;
            }

            const char *old_sha = find_sha256_in_files(old_files, p->valuestring);
            if (old_sha != NULL && strcasecmp(old_sha, s->valuestring) == 0) {
                continue;  // ✅ 未变化
            }

            file_idx++;
            int file_size = cJSON_IsNumber(sz) ? sz->valueint : 0;
            char staging_path[384];
            snprintf(staging_path, sizeof(staging_path), "%s/%s",
                     cfg_staging_dir(), p->valuestring);

            cloud_ota_assets_emit(event_cb, CLOUD_OTA_EVENT_ASSETS_FILE_START,
                                  p->valuestring, info->version,
                                  (uint8_t)(file_idx > 255 ? 255 : file_idx),
                                  to_download);

            // 🔗 manifest 里的 url 常为相对路径（/api/...），需拼上 manifest_url 的 origin
            char abs_url[640];
            resolve_file_url(info->manifest_url, u->valuestring, abs_url, sizeof(abs_url));

            esp_err_t derr = ESP_FAIL;
            for (int attempt = 1; attempt <= ASSETS_FILE_RETRIES; ++attempt) {
                ESP_LOGI(TAG, "📥 [%d/%d] %s (attempt %d)",
                         file_idx, to_download, p->valuestring, attempt);
                derr = http_download_to_file(abs_url, staging_path,
                                             file_size, s->valuestring,
                                             event_cb, bytes_done,
                                             to_download_bytes);
                if (derr == ESP_OK) break;
                vTaskDelay(pdMS_TO_TICKS(500));
            }
            if (derr != ESP_OK) {
                ESP_LOGE(TAG, "❌ 文件下载多次失败: %s", p->valuestring);
                goto cleanup;
            }
            bytes_done += file_size;
        }

        // 🔄 apply：staging → 目标（每文件独立 unlink + rename）
        cJSON_ArrayForEach(it, new_files) {
            cJSON *p = cJSON_GetObjectItemCaseSensitive(it, "path");
            cJSON *s = cJSON_GetObjectItemCaseSensitive(it, "sha256");
            if (!cJSON_IsString(p) || !cJSON_IsString(s)) continue;

            // 🛡️ 二次校验：apply 阶段拼接目标路径前再守一次门
            if (!assets_path_is_safe(p->valuestring)) {
                ESP_LOGE(TAG, "❌ apply 阶段拒绝非法路径: %s", p->valuestring);
                goto cleanup;
            }

            const char *old_sha = find_sha256_in_files(old_files, p->valuestring);
            if (old_sha != NULL && strcasecmp(old_sha, s->valuestring) == 0) continue;

            char staging_path[384];
            char target_path[384];
            snprintf(staging_path, sizeof(staging_path), "%s/%s",
                     cfg_staging_dir(), p->valuestring);
            snprintf(target_path, sizeof(target_path), "%s/%s",
                     cfg_sdcard_root(), p->valuestring);

            if (ensure_parent_dir(target_path) != ESP_OK) {
                ESP_LOGE(TAG, "❌ 目标目录创建失败: %s", target_path);
                goto cleanup;
            }
            unlink(target_path);  // 🗑️ FAT rename 不能覆盖，先删
            if (rename(staging_path, target_path) != 0) {
                ESP_LOGE(TAG, "❌ rename 失败 %s -> %s (errno=%d)",
                         staging_path, target_path, errno);
                goto cleanup;
            }
        }
    }

    // 🗑️ 删除旧 manifest 中存在、新 manifest 中不存在的文件
    if (old_files != NULL) {
        cJSON *it;
        cJSON_ArrayForEach(it, old_files) {
            cJSON *p = cJSON_GetObjectItemCaseSensitive(it, "path");
            if (!cJSON_IsString(p)) continue;
            // 🛡️ 删除前同样要守门：哪怕旧 manifest 曾写入，也不允许 ../ 等路径跳出根目录
            if (!assets_path_is_safe(p->valuestring)) {
                ESP_LOGW(TAG, "⚠️ 跳过非法旧路径删除: %s", p->valuestring);
                continue;
            }
            if (find_sha256_in_files(new_files, p->valuestring) != NULL) continue;

            char target[384];
            snprintf(target, sizeof(target), "%s/%s",
                     cfg_sdcard_root(), p->valuestring);
            if (unlink(target) == 0) {
                ESP_LOGI(TAG, "🗑️ 删除废弃素材: %s", p->valuestring);
            }
        }
    }

    // 💾 写新 manifest + NVS 版本
    if (save_local_manifest(manifest_text) != ESP_OK) {
        ESP_LOGE(TAG, "❌ 本地 manifest 保存失败");
        goto cleanup;
    }
    save_version_to_nvs(info->version);

    // 🧹 清理 staging
    rmdir_recursive(cfg_staging_dir());

    ESP_LOGI(TAG, "✅ 素材 OTA 完成: %s", info->version);
    cloud_ota_assets_emit(event_cb, CLOUD_OTA_EVENT_ASSETS_DONE,
                          installed, info->version, 100, 0);
    result = CLOUD_OTA_RESULT_UPDATED;

cleanup:
    if (manifest_text) free(manifest_text);
    if (new_root) cJSON_Delete(new_root);
    if (old_root) cJSON_Delete(old_root);

    if (result != CLOUD_OTA_RESULT_UPDATED) {
        cloud_ota_assets_emit(event_cb, CLOUD_OTA_EVENT_ASSETS_FAIL,
                              installed, info->version, 0, 0);
    }

    // 🛡️ 恢复 TWDT
    assets_wdt_restore();

    // ✅ 恢复业务
    if (s_cfg.on_exit) s_cfg.on_exit(result == CLOUD_OTA_RESULT_UPDATED);

    return result;
}

// ─────────────────────────────────────────────────────────────
// 🔧 初始化
// ─────────────────────────────────────────────────────────────

bool cloud_ota_assets_is_initialized(void)
{
    return s_initialized;
}

esp_err_t cloud_ota_assets_init(const cloud_ota_assets_config_t *config)
{
    if (config == NULL) return ESP_ERR_INVALID_ARG;
    s_cfg = *config;
    s_initialized = true;
    ESP_LOGI(TAG, "🔧 素材 OTA 初始化: root=%s manifest=%s staging=%s",
             cfg_sdcard_root(), cfg_manifest_path(), cfg_staging_dir());
    return ESP_OK;
}
