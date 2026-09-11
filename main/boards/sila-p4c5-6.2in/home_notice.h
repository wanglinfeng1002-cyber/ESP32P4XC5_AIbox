#pragma once

#include <cstdint>
#include <string>
#include "device_state.h"

// 仅由 LVGL 任务更新。激活等持久提示优先于有时限的普通通知。
class HomeNotice {
public:
    struct Text { std::string title; std::string detail; };

    void SetState(DeviceState state) {
        if (state == state_) return;
        state_ = state;
        status_.clear();
        detail_.clear();
        code_.clear();
        notification_.clear();
    }

    void SetStatus(DeviceState state, const char* text) {
        SetState(state);
        status_ = text ? text : "";
    }

    void SetMessage(const char* text, int64_t now_ms) {
        if (!text || !*text) return;
        if (IsPersistent()) {
            detail_ = text;
            if (state_ == kDeviceStateActivating) {
                code_.clear();
                for (size_t i = 0; i < detail_.size();) {
                    if (detail_[i] < '0' || detail_[i] > '9') { ++i; continue; }
                    size_t end = i;
                    while (end < detail_.size() && detail_[end] >= '0' && detail_[end] <= '9') ++end;
                    if (end - i == 6) { code_ = detail_.substr(i, 6); break; }
                    i = end;
                }
            }
        } else {
            Notify(text, 5000, now_ms);
        }
    }

    void Notify(const char* text, int duration_ms, int64_t now_ms) {
        notification_ = text ? text : "";
        notification_until_ms_ = now_ms + (duration_ms > 0 ? duration_ms : 3000);
    }

    Text Get(bool connected, bool configuring, int64_t now_ms) const {
        if (configuring || state_ == kDeviceStateWifiConfiguring) {
            return {"等待配网", "点击 Wi-Fi 信号选择网络"};
        }
        if (state_ == kDeviceStateActivating) {
            // 激活码不受普通通知、TTS 分句结束或重复查询状态影响。
            std::string detail = detail_;
            if (!code_.empty()) {
                const auto position = detail.find(code_);
                if (position != std::string::npos) detail.erase(position, code_.size());
                const auto first = detail.find_first_not_of(" \r\n\t");
                const auto last = detail.find_last_not_of(" \r\n\t");
                detail = first == std::string::npos ? "" : detail.substr(first, last - first + 1);
                if (detail == "xiaozhi.me") detail = "请前往 xiaozhi.me 激活设备";
            }
            return {code_.empty() ? (status_.empty() ? "正在连接服务" : status_) : "激活码：" + code_,
                    detail.empty() ? "请稍候" : detail};
        }
        if (state_ == kDeviceStateUpgrading || state_ == kDeviceStateFatalError) {
            return {status_.empty() ? "设备提示" : status_, detail_};
        }
        if (!notification_.empty() && now_ms < notification_until_ms_) {
            return {"设备提示", notification_};
        }
        if (!connected) return {"未联网", "点击右侧 Wi-Fi 信号进行配网"};
        if (state_ == kDeviceStateStarting) return {"正在启动", status_};
        return {};
    }

private:
    bool IsPersistent() const {
        return state_ == kDeviceStateActivating || state_ == kDeviceStateUpgrading ||
               state_ == kDeviceStateFatalError || state_ == kDeviceStateWifiConfiguring;
    }
    DeviceState state_ = kDeviceStateUnknown;
    std::string status_, detail_, code_, notification_;
    int64_t notification_until_ms_ = 0;
};
