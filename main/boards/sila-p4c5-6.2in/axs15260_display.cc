// -*- coding: utf-8 -*-
// 设计说明见 axs15260_display.h。

#include "axs15260_display.h"
#include "xl_provision_backend.h"
#include "home_notice.h"

#include "application.h"
#include "board.h"
#include "display/lvgl_display/lvgl_theme.h"
#include "settings.h"
#include "wifi_board.h"

#include <wifi_manager.h>

#include <esp_heap_caps.h>
#include <driver/ppa.h>
#include <esp_lcd_mipi_dsi.h>
#include <esp_lcd_panel_ops.h>
#include <esp_log.h>
#include <esp_lvgl_port.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <ctime>
#include <cstring>
#include <cstdio>

extern "C" {
#include "app_assets.h"
#include "app_page_runtime.h"
#include "app_screen.h"
#include "app_task_manager.h"
#include "audio_spectrum_page.h"
#include "desktop_home.h"
#include "flip_clock.h"
#include "lv_main_menu.h"
#include "ui_stock_viewer.h"
#include "xz_reminder.h"
#include "xz_shell.h"
}

extern "C" bool wifi_scanner_is_connected(void) {
    return WifiManager::GetInstance().IsConnected();
}

#define TAG "Axs15260Display"

// XL 界面的音量/亮度/主题偏好，沿用 6.2in-desk-setup 分支的 NVS 命名空间，
// 换框架后设备上已保存的设置继续可用。
#define XL_PREFS_NS "xl_ui"

namespace {

constexpr size_t kPixelBytes = 3;
constexpr size_t kBufferAlignment = 128;
static esp_lcd_panel_handle_t s_dpi_panel = nullptr;
static uint8_t* s_frame_buffers[2] = {};
static uint8_t s_front_buffer = 0;
static bool s_retiring[2] = {};
static uint32_t s_retired_at[2] = {};
static std::atomic<uint32_t> s_frame_count{0};
// 状态由持有 LVGL 锁的代码更新；DPI 中断只递增帧计数。
enum class StartupBacklight { BuildingDesktop, AwaitingSubmit, AwaitingScan, On };
static StartupBacklight s_startup_backlight = StartupBacklight::BuildingDesktop;
static uint32_t s_first_desktop_submit;
static SemaphoreHandle_t s_frame_done = nullptr;
static ppa_client_handle_t s_ppa = nullptr;
static uint32_t s_panel_width = 0;
static uint32_t s_panel_height = 0;

static bool IRAM_ATTR OnFrameDone(esp_lcd_panel_handle_t,
                                 esp_lcd_dpi_panel_event_data_t*, void*) {
    s_frame_count.fetch_add(1, std::memory_order_relaxed);
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_frame_done, &woken);
    return woken == pdTRUE;
}

static bool WaitForBackBuffer(uint8_t back) {
    const int64_t started = esp_timer_get_time();
    // IDF 5.5.5 / 6.1 的 DMA 在帧完成中断中重新挂链，等待两帧后才可复用旧缓冲。
    while (s_retiring[back] &&
           uint32_t(s_frame_count.load(std::memory_order_relaxed) - s_retired_at[back]) < 2) {
        if (esp_timer_get_time() - started >= 250000) {
            ESP_LOGE(TAG, "显示同步失败：250ms 内未收到足够的帧完成事件");
            return false;
        }
        xSemaphoreTake(s_frame_done, pdMS_TO_TICKS(10));
    }
    s_retiring[back] = false;
    return true;
}

static void FlushFrame(lv_display_t* display, const lv_area_t*, uint8_t* pixels) {
    if (!lv_display_flush_is_last(display)) {
        lv_display_flush_ready(display);
        return;
    }
    const uint8_t back = s_front_buffer ^ 1;
    if (!WaitForBackBuffer(back)) {
        lv_display_flush_ready(display);
        return;
    }

    ppa_srm_oper_config_t operation = {};
    operation.in.buffer = pixels;
    operation.in.pic_w = lv_display_get_buf_active(display)->header.stride / kPixelBytes;
    operation.in.pic_h = lv_display_get_vertical_resolution(display);
    operation.in.block_w = lv_display_get_horizontal_resolution(display);
    operation.in.block_h = operation.in.pic_h;
    operation.in.srm_cm = PPA_SRM_COLOR_MODE_RGB888;
    operation.out.buffer = s_frame_buffers[back];
    operation.out.buffer_size = s_panel_width * s_panel_height * kPixelBytes;
    operation.out.pic_w = s_panel_width;
    operation.out.pic_h = s_panel_height;
    operation.out.srm_cm = PPA_SRM_COLOR_MODE_RGB888;
    operation.rotation_angle = PPA_SRM_ROTATION_ANGLE_90;
    operation.scale_x = 1.0f;
    operation.scale_y = 1.0f;
    operation.mode = PPA_TRANS_MODE_BLOCKING;
    esp_err_t ret = ppa_do_scale_rotate_mirror(s_ppa, &operation);
    if (ret == ESP_OK) {
        // 与正常演示固件一致。PPA 已写入物理后台缓冲，交给 DPI 只切扫描地址。
        // IDF 5.5.5 会回写给定行范围的 Cache，因此只提交首行，避免整帧回写。
        ret = esp_lcd_panel_draw_bitmap(s_dpi_panel, 0, 0, s_panel_width, 1,
                                       s_frame_buffers[back]);
    }
    if (ret == ESP_OK) {
        s_retired_at[s_front_buffer] = s_frame_count.load(std::memory_order_relaxed);
        s_retiring[s_front_buffer] = true;
        s_front_buffer = back;
        if (s_startup_backlight == StartupBacklight::AwaitingSubmit) {
            s_first_desktop_submit = s_frame_count.load(std::memory_order_relaxed);
            s_startup_backlight = StartupBacklight::AwaitingScan;
            ESP_LOGI(TAG, "桌面首帧已提交，背光保持关闭，DPI 帧计数=%" PRIu32, s_first_desktop_submit);
        }
    } else {
        ESP_LOGE(TAG, "显示提交失败：整帧旋转或缓冲切换错误，原因=%s", esp_err_to_name(ret));
    }
    lv_display_flush_ready(display);
}

static lv_display_t* CreateFrameDisplay(esp_lcd_panel_handle_t panel, int width, int height) {
    s_dpi_panel = panel;
    s_panel_width = width;
    s_panel_height = height;
    ESP_ERROR_CHECK(esp_lcd_dpi_panel_get_frame_buffer(panel, 2,
                    reinterpret_cast<void**>(&s_frame_buffers[0]),
                    reinterpret_cast<void**>(&s_frame_buffers[1])));
    s_frame_done = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(s_frame_done ? ESP_OK : ESP_ERR_NO_MEM);
    ppa_client_config_t ppa_config = {};
    ppa_config.oper_type = PPA_OPERATION_SRM;
    ppa_config.max_pending_trans_num = 1;
    ESP_ERROR_CHECK(ppa_register_client(&ppa_config, &s_ppa));

    esp_lcd_dpi_panel_event_callbacks_t callbacks = {};
    callbacks.on_frame_buf_complete = OnFrameDone;
    ESP_ERROR_CHECK(esp_lcd_dpi_panel_register_event_callbacks(panel, &callbacks, nullptr));

    const size_t buffer_bytes = (size_t(width) * height * kPixelBytes + kBufferAlignment - 1)
                               & ~(kBufferAlignment - 1);
    void* buffer = heap_caps_aligned_calloc(kBufferAlignment, 1, buffer_bytes,
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_ERROR_CHECK(buffer ? ESP_OK : ESP_ERR_NO_MEM);
    lv_display_t* display = lv_display_create(width, height);
    ESP_ERROR_CHECK(display ? ESP_OK : ESP_ERR_NO_MEM);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB888);
    lv_display_set_buffers(display, buffer, nullptr, buffer_bytes, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(display, FlushFrame);
    lv_display_set_rotation(display, LV_DISPLAY_ROTATION_90);
    ESP_LOGI(TAG, "显示路径：RGB888 整帧旋转、双帧缓冲同步切换（1280x452）");
    return display;
}

#if CONFIG_XZ_DISPLAY_DIAGNOSTICS
// 回调和统计定时器均在持有 port 锁的 LVGL 任务执行。
struct RenderStatistics {
    int64_t start_us = 0;
    int64_t total_us = 0;
    int64_t max_us = 0;
    uint32_t frames = 0;
};
RenderStatistics s_render_stats;

void OnRenderEvent(lv_event_t* event) {
    if (lv_event_get_code(event) == LV_EVENT_RENDER_START) {
        s_render_stats.start_us = esp_timer_get_time();
    } else if (lv_event_get_code(event) == LV_EVENT_RENDER_READY) {
        const auto elapsed = esp_timer_get_time() - s_render_stats.start_us;
        s_render_stats.total_us += elapsed;
        if (elapsed > s_render_stats.max_us) s_render_stats.max_us = elapsed;
        ++s_render_stats.frames;
    }
}

void PrintRenderStatistics(lv_timer_t*) {
    ESP_LOGI(TAG, "界面绘制统计：单元=%d 帧数=%" PRIu32 " 平均=%lldus 最大=%lldus 内部堆=%u LVGL栈余量=%u",
             LV_DRAW_SW_DRAW_UNIT_CNT, s_render_stats.frames,
             s_render_stats.frames ? s_render_stats.total_us / s_render_stats.frames : 0LL,
             s_render_stats.max_us, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)uxTaskGetStackHighWaterMark(nullptr));
    s_render_stats = {};
}
#endif

int s_volume = 70;
int s_brightness = 75;
int s_theme = 0;

// ── 界面更新一律排队，绝不在调用方的任务上直接动 LVGL ──────────────────────
// ⚠️ 血的教训：SetStatus / ShowNotification / SetChatMessage 这些是被 xiaozhi 从
//    「谁触发就在谁的任务上」调的。Wi-Fi 事件那条路径是
//        WifiManager::NotifyEvent → WifiBoard::OnNetworkEvent
//        → Application 的网络事件回调 → display->ShowNotification()
//    跑在 esp_event 的 sys_evt 任务上，栈只有 CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE
//    （默认 2304 字节）。上游 LvglDisplay 那几个函数只是 lv_label_set_text，撑得住；
//    本板的 xz_shell_add_message 要建控件 + 跑一次完整 lv_obj_update_layout，
//    LVGL 的布局是递归的，直接把 sys_evt 栈打穿 →「Stack protection fault」连续重启
//    （实测在连上 Wi-Fi、报 NetworkEvent::Connecting 的那一刻必崩）。
//    所以这里改成：任何任务都只往队列里塞一份拷贝，真正的界面操作统一由 LVGL 任务
//    （16KB 栈）在 UiTick 里做。这也是换框架前 main.c 用的同一套办法。
enum class UiKind { kStatus, kEmotion, kMessage, kClear, kReminderAlert, kNotification };

struct UiMsg {
    UiKind kind;
    xz_shell_role_t role;
    xz_shell_state_t state;
    DeviceState device_state;
    int duration_ms;
    char text[];        // 柔性数组，字符串跟在结构体后面
};

QueueHandle_t s_ui_queue = nullptr;
HomeNotice s_home_notice;

void PostUi(UiKind kind, xz_shell_role_t role, xz_shell_state_t state, const char* text,
            int duration_ms = 3000) {
    if (s_ui_queue == nullptr) {
        return;             // 界面还没建好，早期消息直接丢
    }
    const size_t len = text != nullptr ? strlen(text) : 0;
    auto* msg = static_cast<UiMsg*>(
        heap_caps_malloc(sizeof(UiMsg) + len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (msg == nullptr) {
        return;
    }
    msg->kind = kind;
    msg->role = role;
    msg->state = state;
    msg->device_state = Application::GetInstance().GetDeviceState();
    msg->duration_ms = duration_ms;
    if (len != 0) {
        memcpy(msg->text, text, len);
    }
    msg->text[len] = '\0';
    if (xQueueSend(s_ui_queue, &msg, 0) != pdPASS) {
        ESP_LOGW(TAG, "界面消息队列已满，丢弃一条（kind=%d）", static_cast<int>(kind));
        free(msg);
    }
}

// 只在 LVGL 任务里调用
void DrainUiQueue() {
    UiMsg* msg = nullptr;
    // 单次最多处理 8 条，别让一波长回复把这一帧渲染拖死
    for (int i = 0; i < 8 && xQueueReceive(s_ui_queue, &msg, 0) == pdPASS; ++i) {
        switch (msg->kind) {
        case UiKind::kReminderAlert:
            flip_clock_show_reminder_alert(msg->text);
            break;
        case UiKind::kStatus:
            s_home_notice.SetStatus(msg->device_state, msg->text);
            xz_shell_set_status(msg->state, msg->text);
            break;
        case UiKind::kNotification:
            s_home_notice.SetState(msg->device_state);
            s_home_notice.Notify(msg->text, msg->duration_ms, esp_timer_get_time() / 1000);
            break;
        case UiKind::kEmotion:
            xz_shell_set_emotion(msg->text);
            break;
        case UiKind::kMessage:
            if (msg->role == XZ_ROLE_SYSTEM) {
                s_home_notice.SetState(msg->device_state);
                s_home_notice.SetMessage(msg->text, esp_timer_get_time() / 1000);
            }
            if (msg->text[0] == '\0') {
                // xiaozhi 用空串表示「这条到此为止」，对气泡列表就是结束本轮合并
                xz_shell_end_bot_turn();
            } else {
                xz_shell_add_message(msg->role, msg->text);
            }
            break;
        case UiKind::kClear:
            xz_shell_clear_messages();
            break;
        }
        free(msg);
    }
}

void ReturnToDesktopHome(void* user_ctx) {
    (void)user_ctx;
    app_task_manager_request_switch(APP_PAGE_HOME);
}

void PageHomeEnter(void*) {
    xz_shell_set_clock_visible(false);
    xz_shell_set_chat_active(false);
    desktop_home_set_visible(true);
}

void PageHomeExit(void*) {
    desktop_home_set_visible(false);
}

void PageFlipClockEnter(void*) {
    desktop_home_set_visible(false);
    xz_shell_set_chat_active(false);
    xz_shell_set_clock_visible(true);
}

void PageFlipClockExit(void*) {
    xz_shell_set_clock_visible(false);
}

void PageAiChatEnter(void*) {
    desktop_home_set_visible(false);
    xz_shell_set_chat_active(true);
    // 用户主动从桌面或时钟点进 AI 聊天且已联网待机时，直接开启一次聆听
    auto& app = Application::GetInstance();
    if (app.GetDeviceState() == kDeviceStateIdle && WifiManager::GetInstance().IsConnected()) {
        app.Schedule([]() {
            auto& a = Application::GetInstance();
            if (a.GetDeviceState() == kDeviceStateIdle) {
                a.ToggleChatState();
            }
        });
    }
}

void PageAiChatExit(void*) {
    xz_shell_set_chat_active(false);
}

void PageStockEnter(void*) {
    desktop_home_set_visible(false);
    ui_stock_viewer_set_back_cb(ReturnToDesktopHome, nullptr);
    ui_stock_viewer_create(lv_layer_top());
    ui_stock_viewer_show();
}

void PageStockExit(void*) {
    ui_stock_viewer_destroy();
}

void PageGameEnter(void*) {
    desktop_home_set_visible(false);
    ui_main_menu_set_home_cb(ReturnToDesktopHome, nullptr);
    ui_main_menu_create(lv_layer_top());
}

void PageGameExit(void*) {
    app_destroy_current_screen();
}

void PageAudioSpectrumEnter(void*) {
    desktop_home_set_visible(false);
    audio_spectrum_page_set_back_cb(ReturnToDesktopHome, nullptr);
    audio_spectrum_page_enter(lv_layer_top());
}

void PageAudioSpectrumExit(void*) {
    audio_spectrum_page_exit();
}

bool s_provision_saw_config_mode = false;

void PageProvisionEnter(void*) {
    desktop_home_set_visible(false);
    auto& app = Application::GetInstance();
    if (app.GetDeviceState() == kDeviceStateActivating ||
        app.GetDeviceState() == kDeviceStateUpgrading) {
        ESP_LOGW(TAG, "当前设备正在激活或升级，暂不切入配网模式");
        app_task_manager_request_switch(APP_PAGE_HOME);
        return;
    }
    s_provision_saw_config_mode = WifiManager::GetInstance().IsConfigMode();
    if (!s_provision_saw_config_mode) {
        app.Schedule([]() {
            static_cast<WifiBoard&>(Board::GetInstance()).EnterWifiConfigMode();
        });
    }
    XlProvisionOpen();
}

void PageProvisionExit(void*) {
    s_provision_saw_config_mode = false;
    XlProvisionClose();
}

void RegisterDesktopPages() {
    app_task_manager_init();
    const app_page_ops_t home_ops = {PageHomeEnter, PageHomeExit, nullptr};
    const app_page_ops_t clock_ops = {PageFlipClockEnter, PageFlipClockExit, nullptr};
    const app_page_ops_t chat_ops = {PageAiChatEnter, PageAiChatExit, nullptr};
    const app_page_ops_t stock_ops = {PageStockEnter, PageStockExit, nullptr};
    const app_page_ops_t game_ops = {PageGameEnter, PageGameExit, nullptr};
    const app_page_ops_t spectrum_ops = {PageAudioSpectrumEnter, PageAudioSpectrumExit, nullptr};
    const app_page_ops_t prov_ops = {PageProvisionEnter, PageProvisionExit, nullptr};

    app_task_manager_register_page(APP_PAGE_HOME, &home_ops);
    app_task_manager_register_page(APP_PAGE_FLIP_CLOCK, &clock_ops);
    app_task_manager_register_page(APP_PAGE_AI_CHAT, &chat_ops);
    app_task_manager_register_page(APP_PAGE_STOCK, &stock_ops);
    app_task_manager_register_page(APP_PAGE_GAME, &game_ops);
    app_task_manager_register_page(APP_PAGE_AUDIO_SPECTRUM, &spectrum_ops);
    app_task_manager_register_page(APP_PAGE_PROVISION, &prov_ops);
}

// 首页按钮全部在 LVGL 任务里回调；音量/亮度/网络这些会阻塞的动作交给主任务执行，
// 绝不在 LVGL 回调里直接做，否则渲染会被 I2C/NVS 拖住。
void OnHomeAction(flip_action_t action, int value) {
    auto& app = Application::GetInstance();
    switch (action) {
    case FLIP_ACTION_HOME:
        app_task_manager_request_switch(APP_PAGE_HOME);
        break;
    case FLIP_ACTION_CHAT:
        app_task_manager_request_switch(APP_PAGE_AI_CHAT);
        break;
    case FLIP_ACTION_WIFI:
        if (app.GetDeviceState() == kDeviceStateActivating ||
            app.GetDeviceState() == kDeviceStateUpgrading) {
            flip_clock_show_notice_details();
            break;
        }
        app_task_manager_request_switch(APP_PAGE_PROVISION);
        break;
    case FLIP_ACTION_VOLUME:
        s_volume = value;
        app.Schedule([value]() {
            auto codec = Board::GetInstance().GetAudioCodec();
            if (codec != nullptr) {
                codec->SetOutputVolume(value);
            }
            Settings settings(XL_PREFS_NS, true);
            settings.SetInt("volume", value);
        });
        break;
    case FLIP_ACTION_BRIGHTNESS:
        s_brightness = value;
        app.Schedule([value]() {
            Board::GetInstance().GetBacklight()->SetBrightness(value, true);
            Settings settings(XL_PREFS_NS, true);
            settings.SetInt("brightness", value);
        });
        break;
    case FLIP_ACTION_THEME:
        s_theme = value;
        app.Schedule([value]() {
            Settings settings(XL_PREFS_NS, true);
            settings.SetInt("theme", value);
        });
        break;
    }
}

// 状态栏时钟与 Wi-Fi 信号统一放在 LVGL 定时器里轮询。
void UiTick(lv_timer_t* timer) {
    (void)timer;

    if (s_startup_backlight == StartupBacklight::AwaitingScan) {
        // IDF 6.1 在 DMA 完成中断中挂接下一帧；提交时可能已有旧帧中断在途。
        // 留出一次在途中断、一次换缓冲和一次完整扫描，然后才恢复背光。
        const uint32_t frames = s_frame_count.load(std::memory_order_relaxed) - s_first_desktop_submit;
        if (frames >= 3) {
            Board::GetInstance().GetBacklight()->RestoreBrightness();
            s_startup_backlight = StartupBacklight::On;
            ESP_LOGI(TAG, "桌面首帧扫描完成，已恢复背光，提交后 DPI 完成 %" PRIu32 " 帧", frames);
        }
    } else if (s_startup_backlight == StartupBacklight::AwaitingSubmit) {
        lv_obj_invalidate(lv_screen_active());
    }

    // 界面消息每 50ms 排一次，聊天字幕才跟得上语音
    DrainUiQueue();

    // 时钟/信号/配网这些每 500ms 看一次就够，不必每帧都查
    static int slow_div = 0;
    if (++slow_div < 10) {
        return;
    }
    slow_div = 0;

    time_t now = time(nullptr);
    struct tm tm_now;
    char hhmm[8] = "--:--";
    const bool clock_valid = localtime_r(&now, &tm_now) != nullptr && tm_now.tm_year >= 125;
    if (clock_valid) {
        strftime(hhmm, sizeof(hhmm), "%H:%M", &tm_now);
    }
    xz_shell_set_clock(hhmm);
    desktop_home_set_clock(hhmm, clock_valid ? &tm_now : nullptr);

    auto& wifi = WifiManager::GetInstance();
    const DeviceState app_state = Application::GetInstance().GetDeviceState();
    s_home_notice.SetState(app_state);
    const auto notice = s_home_notice.Get(wifi.IsConnected(), wifi.IsConfigMode(),
                                          esp_timer_get_time() / 1000);
    flip_clock_set_notice(notice.title.c_str(), notice.detail.c_str());
    desktop_home_set_notice(notice.title.c_str(), notice.detail.c_str());
    const bool allow_weather_fetch =
        (app_task_manager_current_page() == APP_PAGE_HOME) &&
        (app_state == kDeviceStateIdle);
    home_weather_poll(wifi.IsConnected() && !wifi.IsConfigMode(), allow_weather_fetch);
    static int s_last_level = -1;
    static int s_rssi_div = 0;

    // 降低 C5 ESP-Hosted SDIO RPC 频率：仅首次连网或空闲时每 10 秒查一次 RSSI，
    // 避免对话/连接期间每 500ms 在 LVGL 任务内同步阻塞等待从片应答。
    int level = s_last_level > 0 ? s_last_level : 0;
    if (!wifi.IsConnected()) {
        level = 0;
        s_rssi_div = 0;
    } else if (s_last_level <= 0 ||
               (app_state == kDeviceStateIdle && ++s_rssi_div >= 20)) {
        s_rssi_div = 0;
        int rssi = wifi.GetRssi();
        level = rssi >= -55 ? 4 : rssi >= -65 ? 3 : rssi >= -75 ? 2 : 1;
    }
    if (level != s_last_level) {
        flip_clock_set_wifi_level(level);
        s_last_level = level;
    }

    // 没配网就直接把触摸配网页弹出来；配网完成连上 Wi-Fi 后自动返回桌面。
    if (wifi.IsConfigMode()) {
        s_provision_saw_config_mode = true;
        XlProvisionOpen();
    } else if (wifi.IsConnected()) {
        if (app_task_manager_current_page() == APP_PAGE_PROVISION) {
            if (s_provision_saw_config_mode) {
                app_task_manager_request_switch(APP_PAGE_HOME);
            }
        } else {
            XlProvisionClose();
        }
    }
}

xz_shell_role_t RoleFromString(const char* role) {
    if (role == nullptr) {
        return XZ_ROLE_SYSTEM;
    }
    if (strcmp(role, "user") == 0 || strcmp(role, "我") == 0) {
        return XZ_ROLE_USER;
    }
    if (strcmp(role, "assistant") == 0 || strcmp(role, "小智") == 0) {
        return XZ_ROLE_ASSISTANT;
    }
    return XZ_ROLE_SYSTEM;
}

// ⚠️ 不能用 xz_shell_state_from_status() 猜：它认的是杰理那套中文提示，而 xiaozhi
//    的 zh-CN 文案是「待命 / 聆听中... / 说话中...」，两边对不上。直接读设备状态机。
xz_shell_state_t ShellStateFromDevice() {
    switch (Application::GetInstance().GetDeviceState()) {
    case kDeviceStateListening:   return XZ_SHELL_LISTENING;
    case kDeviceStateSpeaking:    return XZ_SHELL_SPEAKING;
    case kDeviceStateConnecting:
    case kDeviceStateActivating:
    case kDeviceStateUpgrading:   return XZ_SHELL_CONNECTING;
    case kDeviceStateFatalError:  return XZ_SHELL_ERROR;
    default:                      return XZ_SHELL_IDLE;
    }
}

}  // namespace

extern "C" void xz_reminder_show_alert(const char* text) {
    PostUi(UiKind::kReminderAlert, XZ_ROLE_SYSTEM, XZ_SHELL_IDLE, text);
}

Axs15260Display::Axs15260Display(esp_lcd_panel_io_handle_t panel_io,
                                 esp_lcd_panel_handle_t dpi_panel,
                                 esp_lcd_panel_handle_t control_panel,
                                 int width, int height)
    // 基类记录的是物理尺寸；LVGL 逻辑分辨率经旋转后为 height x width
    : LcdDisplay(panel_io, dpi_panel, height, width) {

    ESP_LOGI(TAG, "初始化 LVGL");

    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    // 大屏首帧渲染较重，栈给足；实测 7168 会在复杂界面下溢出。
    // 保留在内部 SRAM，避免界面回调（如删除提醒写 NVS）触发 PSRAM 栈写 Flash 断言。
    port_cfg.task_stack = 16384;
    port_cfg.task_priority = 5;
    port_cfg.task_max_sleep_ms = 15;
    ESP_ERROR_CHECK(lvgl_port_init(&port_cfg));

    ESP_LOGI(TAG, "接入 AXS15260 DSI 显示（物理 %dx%d，旋转 90° 后 %dx%d）",
             width, height, height, width);

    // ⚠️ 所有 LVGL API 必须在 port 锁内调用，否则与渲染任务竞态命中
    //    lv_inv_area 的 rendering_in_progress 断言导致死锁
    if (lvgl_port_lock(0)) {
        (void)control_panel;
        display_ = CreateFrameDisplay(dpi_panel, width, height);
#if CONFIG_XZ_DISPLAY_DIAGNOSTICS
        lv_display_add_event_cb(display_, OnRenderEvent, LV_EVENT_RENDER_START, nullptr);
        lv_display_add_event_cb(display_, OnRenderEvent, LV_EVENT_RENDER_READY, nullptr);
        lv_timer_create(PrintRenderStatistics, 5000, nullptr);
#endif
        lvgl_port_unlock();
    }

    // 当前板只通过 port 锁访问 UI；timer_handler 在其内部获取 LVGL 锁，
    // 业务任务不先获取 lv_lock，避免与 LVGL 回调中的递归 port 锁形成反序等待。
    ESP_LOGI(TAG, "界面调度配置：操作系统=%d 软件绘制单元=%d", LV_USE_OS, LV_DRAW_SW_DRAW_UNIT_CNT);

    ESP_LOGI(TAG, "LVGL 逻辑分辨率 %" PRIu32 "x%" PRIu32,
             lv_display_get_horizontal_resolution(display_),
             lv_display_get_vertical_resolution(display_));
}

void Axs15260Display::SetupUI() {
    if (setup_ui_called_) {
        ESP_LOGW(TAG, "SetupUI() 已调用过，跳过");
        return;
    }
    Display::SetupUI();
    DisplayLockGuard lock(this);

    {   // 读回上次的音量/亮度/主题；键名与 6.2in-desk-setup 分支一致
        Settings settings(XL_PREFS_NS, false);
        s_volume = settings.GetInt("volume", s_volume);
        s_brightness = settings.GetInt("brightness", s_brightness);
        s_theme = settings.GetInt("theme", s_theme);
    }

    if (app_assets_init() != ESP_OK) {
        ESP_LOGE(TAG, "界面素材初始化失败，界面不创建");
        return;
    }

    flip_clock_set_initial_theme(s_theme);
    flip_clock_set_control_values(s_volume, s_brightness);
    flip_clock_set_action_cb(OnHomeAction);

    xz_shell_set_emotion_resolver([](const char* name, void* ctx) {
        return static_cast<Axs15260Display*>(ctx)->ResolveEmotion(name);
    }, this);
    if (xz_shell_create() != ESP_OK) {
        ESP_LOGE(TAG, "XL 界面创建失败");
        return;
    }
    // 开机默认进入多应用图标桌面，先隐藏时钟页，按需切换
    xz_shell_set_clock_visible(false);
    xz_shell_set_chat_active(false);
    if (desktop_home_create(lv_screen_active()) != ESP_OK) {
        ESP_LOGE(TAG, "多应用桌面创建失败");
        return;
    }

    RegisterDesktopPages();

    // 任意页面语音唤醒小智时自动切入 AI 聊天页，对话结束回到桌面
    xz_shell_set_auto_page_cb(
        []() {
            if (app_task_manager_current_page() != APP_PAGE_AI_CHAT) {
                app_task_manager_request_switch(APP_PAGE_AI_CHAT);
            }
        },
        []() {
            if (app_task_manager_current_page() == APP_PAGE_AI_CHAT) {
                app_task_manager_request_switch(APP_PAGE_HOME);
            }
        });

    // 状态栏「首页」按钮：打断当前会话回到多应用桌面
    xz_shell_set_home_cb([]() {
        Application::GetInstance().Schedule([]() {
            Application::GetInstance().AbortSpeaking(kAbortReasonNone);
        });
        app_task_manager_request_switch(APP_PAGE_HOME);
    });
    // 对话页短点击：待机进入对话，回答期间打断；主任务再次检查状态。
    xz_shell_set_wake_cb([]() {
        Application::GetInstance().Schedule([]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateIdle ||
                app.GetDeviceState() == kDeviceStateSpeaking) {
                app.ToggleChatState();
            }
        });
    });

    s_ui_queue = xQueueCreate(32, sizeof(UiMsg*));
    if (s_ui_queue == nullptr) {
        ESP_LOGE(TAG, "创建界面消息队列失败");
        return;
    }
    XlProvisionStart();
    XlProvisionSetCloseCallback([]() {
        if (app_task_manager_current_page() == APP_PAGE_PROVISION) {
            app_task_manager_request_switch(APP_PAGE_HOME);
        }
    });
    tick_timer_ = lv_timer_create(UiTick, 50, nullptr);

    auto codec = Board::GetInstance().GetAudioCodec();
    if (codec != nullptr) {
        codec->SetOutputVolume(s_volume);
    }
    s_startup_backlight = StartupBacklight::AwaitingSubmit;
    lv_obj_invalidate(lv_screen_active());
    ESP_LOGI(TAG, "✅ 多应用桌面已就绪：6 图标启动器 + 时钟 + 小智AI + 股票 + 游戏厅 + ES8389频谱 + 配网");
}

// 下面几个入口都可能被小栈任务（如 sys_evt，2.3KB）调到，
// 只能投队列，不能当场动 LVGL——原因见文件上方 UiMsg 处的注释。
void Axs15260Display::SetStatus(const char* status) {
    PostUi(UiKind::kStatus, XZ_ROLE_SYSTEM, ShellStateFromDevice(), status);
}

bool Axs15260Display::SetEmotion(const char* emotion) {
    if (s_ui_queue == nullptr) {
        return false;
    }
    PostUi(UiKind::kEmotion, XZ_ROLE_SYSTEM, XZ_SHELL_IDLE,
           emotion != nullptr ? emotion : "neutral");
    return true;
}

void Axs15260Display::SetChatMessage(const char* role, const char* content) {
    PostUi(UiKind::kMessage, RoleFromString(role), XZ_SHELL_IDLE, content);
}

void Axs15260Display::RemoveChatMessage(const char* role, const char* content) {
    (void)role;
    (void)content;
}

void Axs15260Display::ClearChatMessages() {
    PostUi(UiKind::kClear, XZ_ROLE_SYSTEM, XZ_SHELL_IDLE, nullptr);
}

void Axs15260Display::ShowNotification(const char* notification, int duration_ms) {
    if (notification == nullptr || *notification == '\0') {
        return;
    }
    PostUi(UiKind::kNotification, XZ_ROLE_SYSTEM, XZ_SHELL_IDLE, notification, duration_ms);
}

void Axs15260Display::ShowNotification(const std::string& notification, int duration_ms) {
    ShowNotification(notification.c_str(), duration_ms);
}

const lv_image_dsc_t* Axs15260Display::ResolveEmotion(const char* name) {
    auto* theme = static_cast<LvglTheme*>(current_theme_);
    auto collection = theme ? theme->emoji_collection() : nullptr;
    if (!collection) return nullptr;
    std::string key = std::string("studio_") + name;
    auto image = collection->GetEmojiImage(key.c_str());
    if (!image && key != "studio_neutral") image = collection->GetEmojiImage("studio_neutral");
    return image && !image->IsGif() ? image->image_dsc() : nullptr;
}

// 状态栏由 flip_clock/xz_shell 自己画，基类那套图标标签在本板不存在
void Axs15260Display::UpdateStatusBar(bool update_all) {
    (void)update_all;
}

// 配色由首页亮度菜单里的三个主题控制（象牙白/浅枫木/赤陶），不接 xiaozhi 主题
void Axs15260Display::SetTheme(Theme* theme) {
    current_theme_ = theme;
}

// 本板不显示摄像头/图片预览
void Axs15260Display::SetPreviewImage(std::unique_ptr<LvglImage> image) {
    (void)image;
}
