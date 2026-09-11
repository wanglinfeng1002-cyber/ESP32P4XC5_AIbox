#pragma once
#include <deque>
#include <mutex>
#include <string>
#include <cstdint>

class ReminderController {
public:
    static ReminderController& GetInstance();
    void RegisterTools();
    void Initialize();
    void Tick();
    void SetOnline(bool online) { online_ = online; }
    void OnTtsStart();
    bool OnTtsStop();
    bool SuppressStt();
    bool OnAlert(const std::string& message);
    void OnDisconnected();
    void OnUserInterrupt();
    void OnSet();
    void StopAlarm();
    bool Announcing() const { return announcing_; }
    bool BlockListening() const { return announcing_ || setting_exit_ || alarm_until_ != 0; }
    int GetDue(char *text, int size) const;
    int Enqueue(const char *text);
private:
    std::mutex queue_mutex_;
    std::deque<std::string> queue_;
    std::string current_;
    bool online_ = false;
    bool announcing_ = false;
    bool setting_exit_ = false;
    bool suppress_stt_ = false;
    bool self_closing_ = false;
    int template_level_ = 0;
    int hangup_retries_ = 0;
    int64_t finish_at_ = 0;
    int64_t detect_at_ = 0;
    int64_t retry_at_ = 0;
    int64_t alarm_until_ = 0;
    int64_t beep_at_ = 0;
    uint32_t audio_before_[4] = {};
    void Begin();
    void SendDetect();
    void OfflineAlarm();
    void Finish();
};
