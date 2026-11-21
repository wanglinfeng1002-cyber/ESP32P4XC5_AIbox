// -*- coding: utf-8 -*-
// 设计与取舍见 xl_provision_backend.h。

#include "xl_provision_backend.h"

#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_lvgl_port.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <cstring>
#include <string>

#include <wifi_manager.h>

extern "C" {
#include "xz_provision.h"
}

#define TAG "XlProvision"

namespace {

// 配网 AP 的网页服务器地址，回环访问自己
constexpr const char* kBaseUrl = "http://192.168.4.1";
// /submit 里包含「连接 + 失败等 3 秒重试一次」，最坏要二十几秒，超时必须给足
constexpr int kSubmitTimeoutMs = 45000;
constexpr int kScanTimeoutMs = 5000;

enum class Cmd { kScan, kConnect };

struct Request {
    Cmd cmd;
    char ssid[33];
    char password[65];
};

QueueHandle_t s_queue = nullptr;
bool s_open = false;
void (*s_close_cb)() = nullptr;

void OnProvisionClosedByUser() {
    s_open = false;
    if (s_close_cb != nullptr) {
        s_close_cb();
    }
}

// ── HTTP 小工具：把响应体收进 std::string ──────────────────────────────────
esp_err_t HttpEventHandler(esp_http_client_event_t* evt) {
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->user_data != nullptr) {
        auto* body = static_cast<std::string*>(evt->user_data);
        body->append(static_cast<const char*>(evt->data), evt->data_len);
    }
    return ESP_OK;
}

bool HttpRequest(const char* path, esp_http_client_method_t method,
                 const char* payload, int timeout_ms, std::string* body) {
    std::string url = std::string(kBaseUrl) + path;
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.method = method;
    cfg.timeout_ms = timeout_ms;
    cfg.event_handler = HttpEventHandler;
    cfg.user_data = body;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) {
        ESP_LOGE(TAG, "创建 HTTP 客户端失败：%s", url.c_str());
        return false;
    }
    if (payload != nullptr) {
        esp_http_client_set_header(client, "Content-Type", "application/json");
        esp_http_client_set_post_field(client, payload, strlen(payload));
    }
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "请求 %s 失败：%s", path, esp_err_to_name(err));
        return false;
    }
    if (status != 200) {
        ESP_LOGW(TAG, "请求 %s 返回 HTTP %d", path, status);
        return false;
    }
    return true;
}

// ── 结果回投到 LVGL 线程 ──────────────────────────────────────────────────
// ⚠️ 不能在本任务里直接调 xz_provision_update()：扫描完成那一下要建最多 24 个按钮
//    并跑一次布局，LVGL 布局是递归的，很容易把工作任务的栈打穿（同样的坑已经在
//    sys_evt 上炸过一次，见 axs15260_display.cc 里 UiMsg 处的注释）。
//    lv_async_call 会让回调在 LVGL 自己的任务（16KB 栈）里执行。
struct ProvisionUiEvent {
    wifi_scanner_event_t event;
    bool has_scan;
    wifi_scanner_scan_result_t scan;
};

void ProvisionUiCb(void* param) {
    auto* ev = static_cast<ProvisionUiEvent*>(param);
    xz_provision_update(ev->event, ev->has_scan ? &ev->scan : nullptr);
    heap_caps_free(ev);
}

void PostToUi(wifi_scanner_event_t event, const wifi_scanner_scan_result_t* scan) {
    auto* ev = static_cast<ProvisionUiEvent*>(
        heap_caps_malloc(sizeof(ProvisionUiEvent), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (ev == nullptr) {
        return;
    }
    ev->event = event;
    ev->has_scan = scan != nullptr;
    if (scan != nullptr) {
        ev->scan = *scan;
    }
    if (lvgl_port_lock(0)) {
        lv_async_call(ProvisionUiCb, ev);
        lvgl_port_unlock();
    } else {
        heap_caps_free(ev);
    }
}

// 取一次 AP 缓存的列表：ESP_OK=拿到（可能 0 条），其它=请求失败
esp_err_t FetchApList(wifi_scanner_scan_result_t* result) {
    if (!WifiManager::GetInstance().IsConfigMode()) {
        // 已经联网/已退出配网模式时 AP 的网页服务器已经停了，没有列表可取
        ESP_LOGW(TAG, "当前不在配网模式，无法获取网络列表");
        return ESP_ERR_INVALID_STATE;
    }

    std::string body;
    if (!HttpRequest("/scan", HTTP_METHOD_GET, nullptr, kScanTimeoutMs, &body)) {
        return ESP_FAIL;
    }

    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        ESP_LOGW(TAG, "扫描结果不是合法 JSON");
        return ESP_ERR_INVALID_RESPONSE;
    }

    cJSON* aps = cJSON_GetObjectItemCaseSensitive(root, "aps");
    cJSON* ap = nullptr;
    cJSON_ArrayForEach(ap, aps) {
        if (result->count >= WIFI_SCANNER_MAX_APS) {
            break;
        }
        cJSON* ssid = cJSON_GetObjectItemCaseSensitive(ap, "ssid");
        if (!cJSON_IsString(ssid) || ssid->valuestring == nullptr || ssid->valuestring[0] == '\0') {
            continue;   // 隐藏 SSID 点不了，直接跳过
        }
        cJSON* rssi = cJSON_GetObjectItemCaseSensitive(ap, "rssi");
        cJSON* authmode = cJSON_GetObjectItemCaseSensitive(ap, "authmode");

        wifi_scanner_ap_t* slot = &result->aps[result->count];
        strlcpy(slot->ssid, ssid->valuestring, sizeof(slot->ssid));
        slot->rssi = cJSON_IsNumber(rssi) ? static_cast<int8_t>(rssi->valuedouble) : 0;
        slot->channel = 0;
        // authmode==WIFI_AUTH_OPEN(0) 表示开放网络，界面据此判断要不要输密码
        slot->auth_mode = cJSON_IsNumber(authmode) ? static_cast<uint8_t>(authmode->valuedouble) : 1;
        result->count++;
    }
    cJSON_Delete(root);
    return ESP_OK;
}

void DoScan() {
    PostToUi(WIFI_SCANNER_EVT_SCAN_STARTED, nullptr);

    // ⚠️ wifi_scanner_scan_result_t 有 24 项、约 1.6KB，放栈上会把任务栈顶掉，用堆
    auto* result = static_cast<wifi_scanner_scan_result_t*>(
        calloc(1, sizeof(wifi_scanner_scan_result_t)));
    if (result == nullptr) {
        PostToUi(WIFI_SCANNER_EVT_SCAN_FAILED, nullptr);
        return;
    }

    // 开机约 6 秒进配网模式，AP 自己那次扫描还没回来，第一次取到的就是空表。
    // 它每 10 秒重扫一次，这里多等几轮，别把空列表直接报给用户。
    constexpr int kMaxAttempts = 6;
    constexpr int kRetryDelayMs = 2500;
    esp_err_t err = ESP_FAIL;
    for (int attempt = 1; attempt <= kMaxAttempts; ++attempt) {
        result->count = 0;
        err = FetchApList(result);
        if (err == ESP_ERR_INVALID_STATE) {
            break;                      // 不在配网模式，再等也没用
        }
        if (err == ESP_OK && result->count > 0) {
            break;
        }
        if (attempt < kMaxAttempts) {
            vTaskDelay(pdMS_TO_TICKS(kRetryDelayMs));
        }
    }

    if (err != ESP_OK) {
        free(result);
        PostToUi(WIFI_SCANNER_EVT_SCAN_FAILED, nullptr);
        return;
    }
    ESP_LOGI(TAG, "扫描到 %u 个网络", static_cast<unsigned>(result->count));
    PostToUi(WIFI_SCANNER_EVT_SCAN_DONE, result);
    free(result);
}

void DoConnect(const Request& req) {
    PostToUi(WIFI_SCANNER_EVT_CONNECTING, nullptr);

    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "ssid", req.ssid);
    cJSON_AddStringToObject(root, "password", req.password);
    char* payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (payload == nullptr) {
        PostToUi(WIFI_SCANNER_EVT_CONNECT_FAILED, nullptr);
        return;
    }

    std::string body;
    bool ok = HttpRequest("/submit", HTTP_METHOD_POST, payload, kSubmitTimeoutMs, &body);
    // 密码用完立刻抹掉，别留在堆上也别进日志
    memset(payload, 0, strlen(payload));
    cJSON_free(payload);

    if (ok) {
        cJSON* resp = cJSON_Parse(body.c_str());
        cJSON* success = resp != nullptr ? cJSON_GetObjectItemCaseSensitive(resp, "success") : nullptr;
        ok = cJSON_IsTrue(success);
        if (!ok && resp != nullptr) {
            cJSON* error = cJSON_GetObjectItemCaseSensitive(resp, "error");
            if (cJSON_IsString(error)) {
                ESP_LOGW(TAG, "配网失败：%s", error->valuestring);
            }
        }
        cJSON_Delete(resp);
    }

    if (!ok) {
        PostToUi(WIFI_SCANNER_EVT_CONNECT_FAILED, nullptr);
        return;
    }

    ESP_LOGI(TAG, "已连接并保存网络：%s", req.ssid);
    PostToUi(WIFI_SCANNER_EVT_CONNECTED, nullptr);

    // 退出配网模式：AP 收到后先回响应再触发 StopConfigAp()，
    // 框架的 WifiBoard 收到 ConfigModeExit 会用刚存的凭据正式连接。
    std::string exit_body;
    if (!HttpRequest("/exit", HTTP_METHOD_POST, "{}", kScanTimeoutMs, &exit_body)) {
        ESP_LOGW(TAG, "通知退出配网模式失败，凭据已保存，重启后仍会自动连接");
    }
}

void WorkerTask(void* arg) {
    (void)arg;
    Request req;
    for (;;) {
        if (xQueueReceive(s_queue, &req, portMAX_DELAY) != pdPASS) {
            continue;
        }
        if (req.cmd == Cmd::kScan) {
            DoScan();
        } else {
            DoConnect(req);
        }
        memset(&req, 0, sizeof(req));   // 别把密码留在任务栈上
    }
}

// xz_provision 的请求回调，运行在 LVGL 线程：只投队列，不做任何网络操作
void OnProvisionRequest(const char* ssid, const char* password) {
    if (s_queue == nullptr) {
        return;
    }
    Request req = {};
    req.cmd = ssid != nullptr ? Cmd::kConnect : Cmd::kScan;
    if (ssid != nullptr) {
        strlcpy(req.ssid, ssid, sizeof(req.ssid));
        strlcpy(req.password, password != nullptr ? password : "", sizeof(req.password));
    }
    if (xQueueSend(s_queue, &req, 0) != pdPASS) {
        ESP_LOGW(TAG, "配网请求队列已满，忽略一次操作");
    }
    memset(&req, 0, sizeof(req));
}

}  // namespace

void XlProvisionStart() {
    if (s_queue != nullptr) {
        return;
    }
    s_queue = xQueueCreate(4, sizeof(Request));
    if (s_queue == nullptr) {
        ESP_LOGE(TAG, "创建配网队列失败");
        return;
    }
    // HTTP 客户端 + cJSON 比较吃栈，给 6KB
    if (xTaskCreate(WorkerTask, "xl_provision", 6144, nullptr, 4, nullptr) != pdPASS) {
        ESP_LOGE(TAG, "创建配网任务失败");
        vQueueDelete(s_queue);
        s_queue = nullptr;
        return;
    }
    xz_provision_set_request_cb(OnProvisionRequest);
    xz_provision_set_close_cb(OnProvisionClosedByUser);
}

void XlProvisionSetCloseCallback(void (*cb)()) {
    s_close_cb = cb;
}

void XlProvisionOpen() {
    if (s_open) {
        return;
    }
    s_open = true;
    xz_provision_open();   // 内部会立刻回调一次请求，触发首次扫描
}

void XlProvisionClose() {
    if (!s_open) {
        return;
    }
    s_open = false;
    xz_provision_close();
}

bool XlProvisionIsOpen() {
    return s_open;
}
