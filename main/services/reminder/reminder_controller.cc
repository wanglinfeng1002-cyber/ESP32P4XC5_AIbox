#include "reminder_controller.h"
#include "reminder_tools.h"
#include "reminder_silence.h"
#include "xz_reminder.h"
#include "application.h"
#include "mcp_server.h"
#include "board.h"
#include "display.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <cstring>

static constexpr const char* TAG = "Reminder";
static constexpr const char* kTemplates[] = {
    "计时已到，请查到期提醒并播报", "查询并播报到期提醒", "到点播报"
};
extern const char reminder_ogg_start[] asm("_binary_reminder_ogg_start");
extern const char reminder_ogg_end[] asm("_binary_reminder_ogg_end");

ReminderController& ReminderController::GetInstance() {
    static ReminderController instance;
    return instance;
}

void ReminderController::RegisterTools() {
    int count;
    auto tools = xz_reminder_tools(&count);
    for (int i = 0; i < count; ++i) {
        auto tool = tools[i];
        McpServer::GetInstance().AddTool(std::make_unique<McpTool>(
            tool.name, tool.description, std::string(tool.schema),
            [tool](const cJSON* args) -> ToolResult {
                char* result = tool.call(args);
                if (!result) {
                    return std::unexpected("提醒工具参数无效或内存不足");
                }
                std::string value(result);
                free(result);
                ESP_LOGI(TAG, "MCP 调用完成：%s，结果=%s", tool.name, value.c_str());
                return ReturnValue(std::move(value));
            }));
    }
    ESP_LOGI(TAG, "已注册闹钟和任务计划的 %d 个 MCP 工具", count);
}

void ReminderController::Initialize() {
    xz_reminder_set_trigger_cb([](const char* text) { return GetInstance().Enqueue(text); });
    xz_reminder_init();
    esp_timer_handle_t timer;
    esp_timer_create_args_t cfg = {};
    cfg.callback = [](void*) {
        // 只唤醒主任务，网络、音频和状态操作不在定时器任务执行。
        xEventGroupSetBits(Application::GetInstance().event_group_, MAIN_EVENT_REMINDER);
    };
    cfg.name = "reminder_dialog";
    ESP_ERROR_CHECK(esp_timer_create(&cfg, &timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, 100000));
}

int ReminderController::Enqueue(const char* text) {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    if (queue_.size() == 16) return -1;
    queue_.emplace_back(text);
    return 0;
}

void ReminderController::OnSet() {
    auto state = Application::GetInstance().GetDeviceState();
    if (!announcing_ && (state == kDeviceStateListening || state == kDeviceStateSpeaking ||
                        state == kDeviceStateConnecting)) {
        setting_exit_ = true;
        finish_at_ = 0;
        ESP_LOGI(TAG, "提醒已设定，确认语结束后等待 1500 ms 再回待机");
    }
}

int ReminderController::GetDue(char* text, int size) const {
    if (!text || size < XZ_REM_TEXT_MAX) return 0;
    snprintf(text, size, "%s", announcing_ ? current_.c_str() : "");
    return announcing_ && !current_.empty();
}

void ReminderController::OnTtsStart() {
    if (announcing_ || setting_exit_) finish_at_ = 0;
}

bool ReminderController::OnTtsStop() {
    if (!announcing_ && !setting_exit_) return false;
    finish_at_ = esp_timer_get_time() + (setting_exit_ ? 1500000 : 1);
    return true;
}

bool ReminderController::SuppressStt() {
    bool suppress = suppress_stt_;
    suppress_stt_ = false;
    if (suppress) ESP_LOGI(TAG, "已隐藏到期提醒指令的用户气泡回显");
    return suppress;
}

void ReminderController::SendDetect() {
    auto& app = Application::GetInstance();
    if (!app.protocol_) return;
    suppress_stt_ = true;
    detect_at_ = esp_timer_get_time();
    app.protocol_->SendWakeWordDetected(kTemplates[template_level_]);
    app.protocol_->SendStartListening(kListeningModeAutoStop);
    ESP_LOGI(TAG, "到期提醒主动播报：%s，指令=%s", current_.c_str(), kTemplates[template_level_]);
}

void ReminderController::Begin() {
    auto& app = Application::GetInstance();
    if (!online_ || !app.protocol_) { OfflineAlarm(); return; }
    announcing_ = true;
    auto counters = app.audio_service_.GetPlaybackCounters();
    audio_before_[0] = counters.received; audio_before_[1] = counters.decoded;
    audio_before_[2] = counters.played; audio_before_[3] = counters.nonzero;
    app.audio_service_.EnableVoiceProcessing(false);
    app.audio_service_.EnableWakeWordDetection(false);
    if (app.GetDeviceState() == kDeviceStateListening) app.protocol_->SendStopListening();
    if (!app.protocol_->IsAudioChannelOpened()) {
        app.SetDeviceState(kDeviceStateIdle);
        app.SetDeviceState(kDeviceStateConnecting);
        Board::GetInstance().SetPowerSaveLevel(PowerSaveLevel::PERFORMANCE);
        if (!app.protocol_->OpenAudioChannel()) { OfflineAlarm(); return; }
    }
    // MQTT 文字和 UDP 音频走不同通道；UDP connect 本身不发包。
    // 主动提醒不采麦克风，必须发送有效静音帧建立回传地址/NAT 映射，不能只发 detect。
    for (int i = 0; i < 3; ++i) {
        auto packet = std::make_unique<AudioStreamPacket>();
        packet->sample_rate = 16000;
        packet->frame_duration = 60;
        packet->payload.assign(std::begin(kReminderSilenceOpus), std::end(kReminderSilenceOpus));
        if (!app.protocol_->SendAudio(std::move(packet))) {
            ESP_LOGW(TAG, "提醒音频通道静音探测发送失败，转为本地提醒");
            OfflineAlarm();
            return;
        }
    }
    ESP_LOGI(TAG, "提醒音频通道已发送 3 帧静音，建立音频回传路径");
    app.SetListeningMode(kListeningModeAutoStop);
    SendDetect();
}

bool ReminderController::OnAlert(const std::string& message) {
    if (!announcing_ || message.find("Detect is only for wake words") == std::string::npos) return false;
    auto& app = Application::GetInstance();
    app.protocol_->SendStopListening();
    if (template_level_ < 2) {
        ++template_level_;
        SendDetect();
    } else {
        ESP_LOGW(TAG, "服务器拒绝所有到期提示，转为本地提醒");
        OfflineAlarm();
    }
    return true;
}

void ReminderController::OnDisconnected() {
    if (self_closing_) { self_closing_ = false; return; }
    setting_exit_ = false;
    finish_at_ = 0;
    if (announcing_ && detect_at_ && esp_timer_get_time() - detect_at_ < 8000000 && hangup_retries_ < 1) {
        ++hangup_retries_;
        retry_at_ = esp_timer_get_time() + 2000000;
        announcing_ = false;
        ESP_LOGW(TAG, "提醒刚发出会话就断开，等待 2 秒重试一次");
    } else if (announcing_) {
        OfflineAlarm();
    }
}

void ReminderController::Finish() {
    auto& app = Application::GetInstance();
    if (announcing_) {
        auto counters = app.audio_service_.GetPlaybackCounters();
        ESP_LOGI(TAG, "提醒音频统计：收包=%lu，解码=%lu，输出=%lu，非零音频=%lu",
                 (unsigned long)(counters.received - audio_before_[0]),
                 (unsigned long)(counters.decoded - audio_before_[1]),
                 (unsigned long)(counters.played - audio_before_[2]),
                 (unsigned long)(counters.nonzero - audio_before_[3]));
    }
    announcing_ = setting_exit_ = suppress_stt_ = false;
    finish_at_ = detect_at_ = 0;
    current_.clear();
    if (app.protocol_ && app.protocol_->IsAudioChannelOpened()) {
        self_closing_ = true;
        app.protocol_->SendStopListening();
        app.protocol_->CloseAudioChannel();
    }
    app.SetDeviceState(kDeviceStateIdle);
    ESP_LOGI(TAG, "提醒播报或设置确认已结束，返回待机");
}

void ReminderController::OfflineAlarm() {
    auto& app = Application::GetInstance();
    announcing_ = setting_exit_ = suppress_stt_ = false;
    finish_at_ = detect_at_ = retry_at_ = 0;
    if (app.protocol_ && app.protocol_->IsAudioChannelOpened()) {
        self_closing_ = true;
        app.protocol_->SendStopListening();
        app.protocol_->CloseAudioChannel();
    }
    app.SetDeviceState(kDeviceStateIdle);
    app.audio_service_.ResetDecoder();
    alarm_until_ = esp_timer_get_time() + 30000000;
    beep_at_ = 0;
    xz_reminder_show_alert(current_.c_str());
    ESP_LOGI(TAG, "离线提醒：%s，响铃最长 30 秒，点击知道了停止", current_.c_str());
}

void ReminderController::StopAlarm() {
    if (!alarm_until_) return;
    alarm_until_ = 0;
    current_.clear();
    Application::GetInstance().audio_service_.ResetDecoder();
    ESP_LOGI(TAG, "离线提醒响铃已停止");
}

void ReminderController::OnUserInterrupt() {
    announcing_ = setting_exit_ = suppress_stt_ = false;
    finish_at_ = detect_at_ = retry_at_ = 0;
    StopAlarm();
    current_.clear();
}

void ReminderController::Tick() {
    auto& app = Application::GetInstance();
    int64_t now = esp_timer_get_time();
    if (alarm_until_) {
        app.audio_service_.EnableWakeWordDetection(false);
        app.audio_service_.EnableVoiceProcessing(false);
        if (now >= alarm_until_) {
            StopAlarm();
            app.audio_service_.EnableWakeWordDetection(true);
        } else if (now >= beep_at_ && app.audio_service_.IsPlaybackIdle()) {
            beep_at_ = now + 1000000;
            app.PlaySound(std::string_view(reminder_ogg_start, reminder_ogg_end - reminder_ogg_start));
        }
        return;
    }
    if (retry_at_) {
        if (now >= retry_at_ && app.GetDeviceState() == kDeviceStateIdle) { retry_at_ = 0; Begin(); }
        return;
    }
    if (finish_at_ && now >= finish_at_ && app.audio_service_.IsPlaybackIdle()) { Finish(); return; }
    if (announcing_) {
        // 网络有 IP 但服务不响应时保留本地到点提示，避免提醒无声消失。
        if (!finish_at_ && detect_at_ && now - detect_at_ > 45000000 && app.GetDeviceState() != kDeviceStateSpeaking)
            OfflineAlarm();
        return;
    }
    if (setting_exit_ || !app.audio_service_.IsPlaybackIdle()) return;
    auto state = app.GetDeviceState();
    if (state != kDeviceStateIdle && state != kDeviceStateListening) return;
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (queue_.empty()) return;
        current_ = std::move(queue_.front());
        queue_.pop_front();
    }
    hangup_retries_ = 0;
    Begin();
}

extern "C" void xiaozhi_reminder_set_notify() { ReminderController::GetInstance().OnSet(); }
extern "C" int xiaozhi_reminder_announcing() { return ReminderController::GetInstance().Announcing(); }
extern "C" int xiaozhi_reminder_get_due(char* text, int size) { return ReminderController::GetInstance().GetDue(text, size); }
extern "C" void xiaozhi_reminder_alarm_stop() {
    Application::GetInstance().Schedule([]() {
        auto& app = Application::GetInstance();
        ReminderController::GetInstance().StopAlarm();
        app.GetAudioService().EnableWakeWordDetection(true);
    });
}
