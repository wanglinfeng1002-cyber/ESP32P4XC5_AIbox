// -*- coding: utf-8 -*-
// XL 主界面移植：开机直接进时钟月历，ESP32-P4/C5 负责原生网络与音频。
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "app_assets.h"
#include "app_init.h"
#include "app_page_runtime.h"
#include "board_display.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "flip_clock.h"
#include "sntp_helper.h"
#include "weather_service.h"
#include "wifi_config_store.h"
#include "wifi_scanner.h"
#include "xiaozhi_chat_component.h"
#include "xz_provision.h"
#include "xz_shell.h"

static const char *TAG = "main";
typedef enum { UI_STATUS, UI_MESSAGE, UI_EMOTION, UI_TURN_END, UI_HOME, UI_WIFI, UI_SIGNAL } ui_kind_t;
typedef struct {
    ui_kind_t kind;
    int value;
    char payload[];
} ui_event_t;
typedef enum { CMD_CHAT, CMD_SCAN, CMD_CONNECT, CMD_HOME, CMD_VOLUME, CMD_BRIGHTNESS, CMD_THEME } command_kind_t;
typedef struct {
    command_kind_t kind;
    int value;
    char ssid[33], password[65];
} command_t;
static QueueHandle_t s_ui_queue, s_command_queue;
static int s_volume = 70, s_brightness = 100, s_theme;

// 网络/音频回调只投递副本，不获取 LVGL 锁；工作任务也从不在持锁时操作界面。
static void post_ui(ui_kind_t kind, int value, const void *payload, size_t size) {
    ui_event_t *event = heap_caps_malloc(sizeof(*event) + size + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!event) { ESP_LOGW(TAG, "界面事件分配失败：内存不足"); return; }
    event->kind = kind; event->value = value;
    if (size) memcpy(event->payload, payload, size);
    event->payload[size] = 0;
    if (xQueueSend(s_ui_queue, &event, 0) != pdPASS) {
        ESP_LOGW(TAG, "界面事件队列已满，类型=%d", kind); free(event);
    }
}
static void post_text(ui_kind_t kind, int value, const char *text) {
    post_ui(kind, value, text, text ? strlen(text) : 0);
}
static void on_status(const char *text, void *ctx) {
    (void)ctx;
    if (!text) return;
    ESP_LOGI(TAG, "小智状态：%s", text);
    post_text(UI_STATUS, xz_shell_state_from_status(text), text);
}
static void on_message(const char *role, const char *text, void *ctx) {
    (void)ctx;
    if (!text || !*text) return;
    xz_shell_role_t who = XZ_ROLE_SYSTEM;
    if (role && (!strcmp(role, "我") || !strcmp(role, "user"))) who = XZ_ROLE_USER;
    else if (role && (!strcmp(role, "小智") || !strcmp(role, "assistant"))) who = XZ_ROLE_ASSISTANT;
    post_text(UI_MESSAGE, who, text);
}
static void on_emotion(const char *emotion, void *ctx) { (void)ctx; post_text(UI_EMOTION, 0, emotion); }
static void on_turn_end(void *ctx) { (void)ctx; post_text(UI_TURN_END, 0, NULL); }
static void on_chat_exit(void *ctx) { (void)ctx; post_text(UI_HOME, 0, NULL); }
static void on_wifi_event(wifi_scanner_event_t event, const void *data, void *ctx) {
    (void)ctx;
    post_ui(UI_WIFI, event, data, event == WIFI_SCANNER_EVT_SCAN_DONE && data ? sizeof(wifi_scanner_scan_result_t) : 0);
}
static void send_command(const command_t *command) {
    if (xQueueSend(s_command_queue, command, 0) != pdPASS)
        ESP_LOGW(TAG, "操作队列已满，类型=%d", command->kind);
}
static void request_chat(void) {
    xz_shell_exit_standby();
    xz_provision_close();
    xz_shell_set_status(XZ_SHELL_CONNECTING, "正在准备聆听…");
    command_t cmd = {.kind = CMD_CHAT}; send_command(&cmd);
}
static void request_home(void) {
    xz_shell_set_status(XZ_SHELL_IDLE, "待机中");
    command_t cmd = {.kind = CMD_HOME}; send_command(&cmd);
}
static void on_home_action(flip_action_t action, int value) {
    if (action == FLIP_ACTION_CHAT) { request_chat(); return; }
    if (action == FLIP_ACTION_WIFI) { xz_provision_open(); return; }
    command_t cmd = {.value = value};
    cmd.kind = action == FLIP_ACTION_VOLUME ? CMD_VOLUME :
               action == FLIP_ACTION_BRIGHTNESS ? CMD_BRIGHTNESS : CMD_THEME;
    send_command(&cmd);
}
static void request_wifi(const char *ssid, const char *password) {
    command_t cmd = {.kind = ssid ? CMD_CONNECT : CMD_SCAN};
    if (ssid) {
        strlcpy(cmd.ssid, ssid, sizeof(cmd.ssid));
        strlcpy(cmd.password, password ? password : "", sizeof(cmd.password));
    }
    send_command(&cmd);
}

static void ui_tick(lv_timer_t *timer) {
    (void)timer;
    ui_event_t *event;
    for (int n = 0; n < 12 && xQueueReceive(s_ui_queue, &event, 0) == pdPASS; ++n) {
        switch (event->kind) {
        case UI_STATUS:
            if (event->value == XZ_SHELL_LISTENING || event->value == XZ_SHELL_SPEAKING)
                xz_provision_close();
            if (strstr(event->payload, "激活")) xz_shell_exit_standby();
            xz_shell_set_status(event->value, event->payload); break;
        case UI_MESSAGE: xz_shell_add_message(event->value, event->payload); break;
        case UI_EMOTION: xz_shell_set_emotion(event->payload); break;
        case UI_TURN_END: xz_shell_end_bot_turn(); break;
        case UI_HOME: xz_shell_set_status(XZ_SHELL_IDLE, "待机中"); break;
        case UI_WIFI:
            xz_provision_update(event->value, event->value == WIFI_SCANNER_EVT_SCAN_DONE ?
                (const wifi_scanner_scan_result_t *)event->payload : NULL); break;
        case UI_SIGNAL: flip_clock_set_wifi_level(event->value); break;
        }
        free(event);
    }
    time_t now = time(NULL);
    struct tm tm_now;
    char hhmm[8] = "--:--";
    if (localtime_r(&now, &tm_now) && tm_now.tm_year >= 125) strftime(hhmm, sizeof(hhmm), "%H:%M", &tm_now);
    xz_shell_set_clock(hhmm);
}

static void load_preferences(void) {
    nvs_handle_t nvs;
    if (nvs_open("xl_ui", NVS_READONLY, &nvs) != ESP_OK) return;
    uint8_t value;
    if (nvs_get_u8(nvs, "volume", &value) == ESP_OK && value <= 100) s_volume = value;
    if (nvs_get_u8(nvs, "brightness", &value) == ESP_OK && value >= 10 && value <= 100) s_brightness = value;
    if (nvs_get_u8(nvs, "theme", &value) == ESP_OK && value < 3) s_theme = value;
    nvs_close(nvs);
}
static void save_preferences(void) {
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("xl_ui", NVS_READWRITE, &nvs);
    if (err != ESP_OK) { ESP_LOGW(TAG, "打开界面配置失败：%s", esp_err_to_name(err)); return; }
    err = nvs_set_u8(nvs, "volume", s_volume);
    if (err == ESP_OK) err = nvs_set_u8(nvs, "brightness", s_brightness);
    if (err == ESP_OK) err = nvs_set_u8(nvs, "theme", s_theme);
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    if (err != ESP_OK) ESP_LOGW(TAG, "保存界面配置失败：%s", esp_err_to_name(err));
}

static void service_task(void *arg) {
    (void)arg;
    bool wifi_ready = wifi_scanner_init(on_wifi_event, NULL) == ESP_OK;
    bool services_started = false, save_wifi = false, prefs_dirty = false;
    TickType_t prefs_changed = 0, last_signal = 0;
    wifi_config_store_t pending = {0};
    if (wifi_ready && wifi_config_store_load(&pending) == ESP_OK && pending.ssid[0])
        (void)wifi_scanner_connect(pending.ssid, pending.password);
    (void)xiaozhi_chat_component_set_volume(s_volume);
    for (;;) {
        command_t cmd;
        if (xQueueReceive(s_command_queue, &cmd, pdMS_TO_TICKS(250)) == pdPASS) {
            esp_err_t err = ESP_OK;
            switch (cmd.kind) {
            case CMD_HOME:
                err = xiaozhi_chat_component_abort_speaking(); break;
            case CMD_CHAT:
                if (!wifi_ready || !wifi_scanner_is_connected()) {
                    post_text(UI_STATUS, XZ_SHELL_ERROR, "尚未联网，请在首页点击 Wi-Fi 图标配网");
                    break;
                }
                if (!xiaozhi_chat_component_is_running()) {
                    post_text(UI_STATUS, XZ_SHELL_ERROR, "小智正在初始化，请稍后重试"); break;
                }
                err = xiaozhi_chat_component_start_auto_listening(); break;
            case CMD_SCAN:
                err = wifi_ready ? wifi_scanner_start_scan() : ESP_ERR_INVALID_STATE;
                if (err != ESP_OK) on_wifi_event(WIFI_SCANNER_EVT_SCAN_FAILED, NULL, NULL);
                break;
            case CMD_CONNECT:
                strlcpy(pending.ssid, cmd.ssid, sizeof(pending.ssid));
                strlcpy(pending.password, cmd.password, sizeof(pending.password));
                err = wifi_ready ? wifi_scanner_connect(cmd.ssid, cmd.password) : ESP_ERR_INVALID_STATE;
                save_wifi = err == ESP_OK;
                if (err != ESP_OK) on_wifi_event(WIFI_SCANNER_EVT_CONNECT_FAILED, NULL, NULL);
                break;
            case CMD_VOLUME: err = xiaozhi_chat_component_set_volume(cmd.value); s_volume = cmd.value; break;
            case CMD_BRIGHTNESS: err = board_display_backlight_set(cmd.value); s_brightness = cmd.value; break;
            case CMD_THEME: s_theme = cmd.value; break;
            }
            if (cmd.kind >= CMD_VOLUME) { prefs_dirty = true; prefs_changed = xTaskGetTickCount(); }
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "界面操作失败，类型=%d，原因=%s", cmd.kind, esp_err_to_name(err));
                if (cmd.kind == CMD_CHAT) post_text(UI_STATUS, XZ_SHELL_ERROR, "暂时无法开始聆听，请稍后点击重试");
            }
            // 凭据用完即清除工作栈副本，不写入日志。
            memset(&cmd, 0, sizeof(cmd));
        }
        if (wifi_ready && wifi_scanner_is_connected()) {
            if (save_wifi) {
                esp_err_t err = wifi_config_store_save(pending.ssid, pending.password);
                if (err == ESP_OK) { save_wifi = false; memset(pending.password, 0, sizeof(pending.password)); }
                else ESP_LOGW(TAG, "保存 Wi-Fi 信息失败：%s", esp_err_to_name(err));
            }
            if (!services_started) {
                // 获取 IP 后才启动网络服务，避免 lwIP 尚未就绪时发起请求。
                (void)sntp_helper_init();
                if (weather_service_init(NULL, NULL) == ESP_OK) (void)weather_service_start();
                const xiaozhi_chat_component_config_t cfg = {
                    .status_cb = on_status, .message_cb = on_message, .exit_cb = on_chat_exit,
                    .emotion_cb = on_emotion, .turn_end_cb = on_turn_end, .user_ctx = NULL,
                };
                esp_err_t err = xiaozhi_chat_component_start(&cfg);
                services_started = err == ESP_OK;
                if (err != ESP_OK) ESP_LOGE(TAG, "启动小智服务失败：%s", esp_err_to_name(err));
            }
        }
        TickType_t now = xTaskGetTickCount();
        if (now - last_signal >= pdMS_TO_TICKS(2000)) {
            int8_t rssi = -127; int level = 0;
            if (wifi_ready && wifi_scanner_get_rssi(&rssi) == ESP_OK)
                level = rssi >= -55 ? 4 : rssi >= -65 ? 3 : rssi >= -75 ? 2 : 1;
            post_ui(UI_SIGNAL, level, NULL, 0); last_signal = now;
        }
        if (prefs_dirty && now - prefs_changed >= pdMS_TO_TICKS(1500)) {
            save_preferences(); prefs_dirty = false;
        }
    }
}

void app_main(void) {
    ESP_LOGI(TAG, "ESP32-P4 XL 小智启动：默认唤醒词“你好小智”，无开机动画");
    ESP_ERROR_CHECK(app_nvs_init());
    load_preferences();
    s_ui_queue = xQueueCreate(64, sizeof(ui_event_t *));
    s_command_queue = xQueueCreate(24, sizeof(command_t));
    ESP_ERROR_CHECK(s_ui_queue && s_command_queue ? ESP_OK : ESP_ERR_NO_MEM);
    if (app_hosted_wifi_init() != ESP_OK) ESP_LOGW(TAG, "C5 网络初始化失败，继续创建界面");
    ESP_ERROR_CHECK(board_display_init());
    app_page_runtime_init();
    bool ui_ready = false;
    if (app_page_runtime_lvgl_lock(1000)) {
        if (app_assets_init() == ESP_OK) {
            flip_clock_set_initial_theme(s_theme);
            flip_clock_set_control_values(s_volume, s_brightness);
            flip_clock_set_action_cb(on_home_action);
            xz_provision_set_request_cb(request_wifi);
            if (xz_shell_create() == ESP_OK) {
                xz_shell_set_wake_cb(request_chat);
                xz_shell_set_home_cb(request_home);
                lv_timer_create(ui_tick, 50, NULL);
                lv_refr_now(board_display_get_lvgl_display());
                ui_ready = true;
            }
        }
        app_page_runtime_lvgl_unlock();
    }
    if (ui_ready) { vTaskDelay(pdMS_TO_TICKS(50)); ESP_ERROR_CHECK(board_display_backlight_set(s_brightness)); }
    else ESP_LOGE(TAG, "界面创建失败，背光保持关闭");
    ESP_ERROR_CHECK(xTaskCreateWithCaps(service_task, "xl_service", 8192, NULL, 4, NULL,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_LOGI(TAG, "启动完成，主界面与小智服务通过队列交互");
}
