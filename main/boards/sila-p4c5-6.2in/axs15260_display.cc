// -*- coding: utf-8 -*-
// 设计说明见 axs15260_display.h。

#include "axs15260_display.h"
#include "xl_provision_backend.h"

#include "application.h"
#include "board.h"
#include "settings.h"
#include "wifi_board.h"

#include <wifi_manager.h>

#include <esp_log.h>
#include <esp_lvgl_port.h>
#include <ctime>
#include <cstring>
#include <cstdio>

extern "C" {
#include "app_assets.h"
#include "flip_clock.h"
#include "weather_service.h"
#include "xz_shell.h"
}

#define TAG "Axs15260Display"

// XL 界面的音量/亮度/主题偏好，沿用 6.2in-desk-setup 分支的 NVS 命名空间，
// 换框架后设备上已保存的设置继续可用。
#define XL_PREFS_NS "xl_ui"

namespace {

int s_volume = 70;
int s_brightness = 75;
int s_theme = 0;

// 首页按钮全部在 LVGL 任务里回调；音量/亮度/网络这些会阻塞的动作交给主任务执行，
// 绝不在 LVGL 回调里直接做，否则渲染会被 I2C/NVS 拖住。
void OnHomeAction(flip_action_t action, int value) {
    auto& app = Application::GetInstance();
    switch (action) {
    case FLIP_ACTION_CHAT:
        app.Schedule([]() { Application::GetInstance().ToggleChatState(); });
        break;
    case FLIP_ACTION_WIFI:
        // 直接在屏上配网（网络列表 + 虚拟键盘），不需要手机连热点。
        // 已联网时先回到配网模式，否则 AP 的网页服务器没开，拿不到网络列表。
        if (!WifiManager::GetInstance().IsConfigMode()) {
            app.Schedule([]() {
                static_cast<WifiBoard&>(Board::GetInstance()).EnterWifiConfigMode();
            });
        }
        XlProvisionOpen();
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

// 状态栏时钟 + Wi-Fi 信号 + 天气服务启动，统一放在 LVGL 定时器里轮询。
// 天气/万年历由 flip_clock 自己每秒从 weather_service 拷快照，这里只负责起服务。
void UiTick(lv_timer_t* timer) {
    (void)timer;

    time_t now = time(nullptr);
    struct tm tm_now;
    char hhmm[8] = "--:--";
    // tm_year >= 125 即 2025 年之后，用来判断是否已经校过时
    if (localtime_r(&now, &tm_now) != nullptr && tm_now.tm_year >= 125) {
        strftime(hhmm, sizeof(hhmm), "%H:%M", &tm_now);
    }
    xz_shell_set_clock(hhmm);

    auto& wifi = WifiManager::GetInstance();
    static bool s_weather_started = false;
    static int s_last_level = -1;

    int level = 0;
    if (wifi.IsConnected()) {
        int rssi = wifi.GetRssi();
        level = rssi >= -55 ? 4 : rssi >= -65 ? 3 : rssi >= -75 ? 2 : 1;
        if (!s_weather_started) {
            if (weather_service_init(nullptr, nullptr) == ESP_OK &&
                weather_service_start() == ESP_OK) {
                ESP_LOGI(TAG, "天气与万年历服务已启动");
            }
            s_weather_started = true;   // 失败也不重试，避免每 500ms 反复建任务
        }
    }
    if (level != s_last_level) {
        flip_clock_set_wifi_level(level);
        s_last_level = level;
    }

    // 没配网就直接把触摸配网页弹出来（不需要用户先知道去点右上角）；
    // 配好了自动收起。AP 的网页服务器要等到配网模式起来才能取列表。
    if (wifi.IsConfigMode()) {
        XlProvisionOpen();
    } else if (wifi.IsConnected()) {
        XlProvisionClose();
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

Axs15260Display::Axs15260Display(esp_lcd_panel_io_handle_t panel_io,
                                 esp_lcd_panel_handle_t dpi_panel,
                                 esp_lcd_panel_handle_t control_panel,
                                 int width, int height)
    // 基类记录的是物理尺寸；LVGL 逻辑分辨率经旋转后为 height x width
    : LcdDisplay(panel_io, dpi_panel, height, width) {

    ESP_LOGI(TAG, "初始化 LVGL");
    lv_init();

    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    // 大屏首帧渲染较重，栈给足；实测 7168 会在复杂界面下溢出
    port_cfg.task_stack = 16384;
    port_cfg.task_priority = 5;
    port_cfg.task_max_sleep_ms = 15;
    lvgl_port_init(&port_cfg);

    ESP_LOGI(TAG, "接入 AXS15260 DSI 显示（物理 %dx%d，旋转 90° 后 %dx%d）",
             width, height, height, width);

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = panel_io,
        .panel_handle = dpi_panel,
        // 控制面板走 vendor 包装句柄，swap/mirror 等命令由它下发
        .control_handle = control_panel,
        .buffer_size = static_cast<uint32_t>(width * height / 4),
        .double_buffer = true,
        .hres = static_cast<uint32_t>(width),
        .vres = static_cast<uint32_t>(height),
        .monochrome = false,
        // 硬件侧不做任何翻转，旋转全交给 LVGL（实际由 PPA 硬件完成）
        .rotation = { .swap_xy = false, .mirror_x = false, .mirror_y = false },
        // ⚠️ AXS15260 的 DPI 只接受 RGB888，这一项与面板配置必须一致
        .color_format = LV_COLOR_FORMAT_RGB888,
        .flags = {
            .buff_dma = false,     // RGB888 缓冲放 PSRAM，不能用 DMA 能力位
            .buff_spiram = true,
            .sw_rotate = true,     // 开 CONFIG_LVGL_PORT_ENABLE_PPA 后由 PPA 硬件旋转
            .direct_mode = false,
        },
    };

    const lvgl_port_display_dsi_cfg_t dsi_cfg = {
        .flags = { .avoid_tearing = false },
    };

    display_ = lvgl_port_add_disp_dsi(&disp_cfg, &dsi_cfg);
    if (display_ == nullptr) {
        ESP_LOGE(TAG, "lvgl_port_add_disp_dsi 失败");
        return;
    }

    // ⚠️ 所有 LVGL API 必须在 port 锁内调用，否则与渲染任务竞态命中
    //    lv_inv_area 的 rendering_in_progress 断言导致死锁
    if (lvgl_port_lock(0)) {
        lv_display_set_rotation(display_, LV_DISPLAY_ROTATION_90);
        lvgl_port_unlock();
    }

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

    if (xz_shell_create() != ESP_OK) {
        ESP_LOGE(TAG, "XL 界面创建失败");
        return;
    }
    // 状态栏「首页」按钮：打断当前会话回到时钟页
    xz_shell_set_home_cb([]() {
        Application::GetInstance().Schedule([]() {
            Application::GetInstance().AbortSpeaking(kAbortReasonNone);
        });
        xz_shell_enter_standby();
    });
    // 对话页点击空白处重新唤醒
    xz_shell_set_wake_cb([]() {
        Application::GetInstance().Schedule([]() {
            Application::GetInstance().ToggleChatState();
        });
    });

    XlProvisionStart();
    tick_timer_ = lv_timer_create(UiTick, 500, nullptr);

    auto codec = Board::GetInstance().GetAudioCodec();
    if (codec != nullptr) {
        codec->SetOutputVolume(s_volume);
    }
    ESP_LOGI(TAG, "XL 桌搭界面已就绪：翻页时钟月历首页 + 三区对话页");
}

void Axs15260Display::SetStatus(const char* status) {
    DisplayLockGuard lock(this);
    xz_shell_set_status(ShellStateFromDevice(), status);
}

void Axs15260Display::SetEmotion(const char* emotion) {
    DisplayLockGuard lock(this);
    xz_shell_set_emotion(emotion != nullptr ? emotion : "neutral");
}

void Axs15260Display::SetChatMessage(const char* role, const char* content) {
    DisplayLockGuard lock(this);
    if (content == nullptr || *content == '\0') {
        // xiaozhi 用空串表示「清掉当前这条」，对气泡列表来说就是结束本轮合并
        xz_shell_end_bot_turn();
        return;
    }
    xz_shell_add_message(RoleFromString(role), content);
}

void Axs15260Display::ClearChatMessages() {
    DisplayLockGuard lock(this);
    xz_shell_clear_messages();
}

void Axs15260Display::ShowNotification(const char* notification, int duration_ms) {
    (void)duration_ms;
    if (notification == nullptr || *notification == '\0') {
        return;
    }
    // XL 界面没有独立通知条，统一走对话区的系统气泡
    DisplayLockGuard lock(this);
    xz_shell_add_message(XZ_ROLE_SYSTEM, notification);
}

void Axs15260Display::ShowNotification(const std::string& notification, int duration_ms) {
    ShowNotification(notification.c_str(), duration_ms);
}

// 状态栏由 flip_clock/xz_shell 自己画，基类那套图标标签在本板不存在
void Axs15260Display::UpdateStatusBar(bool update_all) {
    (void)update_all;
}

// 配色由首页亮度菜单里的三个主题控制（暖琥珀/浅灰/午夜蓝），不接 xiaozhi 主题
void Axs15260Display::SetTheme(Theme* theme) {
    current_theme_ = theme;
}

// 本板不显示摄像头/图片预览
void Axs15260Display::SetPreviewImage(std::unique_ptr<LvglImage> image) {
    (void)image;
}
