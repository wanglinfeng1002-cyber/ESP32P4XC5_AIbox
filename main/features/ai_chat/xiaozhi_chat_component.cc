// -*- coding: utf-8 -*-
#include "xiaozhi_chat_component.h"

#include <memory>
#include <mutex>
#include <cstring>
#include <new>
#include <string>

#include "app_page_runtime.h"
#include "cJSON.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "xiaozhi_audio_engine.h"
#include "xiaozhi_mqtt_protocol.h"
#include "xiaozhi_ota_client.h"

static const char *TAG = "xz_chat";

namespace {

static constexpr int kContinuousResumeDelayMs = 450;
static constexpr int kContinuousResumeRetryCount = 5;
static constexpr int kContinuousResumeRetryDelayMs = 250;

bool s_running = false;
volatile bool s_config_ready = false;
volatile bool s_stop_requested = false;
volatile bool s_next_listen_is_wakeup = false;
volatile bool s_next_listen_is_auto = false;
volatile bool s_continuous_dialog = false;
TaskHandle_t s_ota_task = nullptr;
TaskHandle_t s_talk_task = nullptr;
TaskHandle_t s_resume_task = nullptr;
TaskHandle_t s_stop_task = nullptr;
xiaozhi_chat_component_config_t s_config = {};
std::mutex s_mutex;
std::unique_ptr<xiaozhi::MqttProtocol> s_protocol;
std::unique_ptr<xiaozhi::AudioEngine> s_audio;
std::string s_pending_wake_word;
int s_output_volume = 70;

esp_err_t EnsureProtocolLocked();
esp_err_t EnsureAudioLocked();
esp_err_t StartWakeDetectionLocked(const char *reason);
void StartWakeDetectionFromEvent(const char *reason);
void ScheduleResumeAutoListeningFromEvent(const char *reason);
void ResumeListeningTask(void *arg);
void StopTask(void *arg);
void WakeDetectedFromAudio(const std::string &wake_word);
void StopCaptureFromEvent(const char *reason);
esp_err_t StartListeningTask(bool auto_listen, bool busy_ok = true);

void DeleteCurrentTask() {
  app_page_runtime_untrack_current_task();
  vTaskDeleteWithCaps(nullptr);
}

// 🧵 任务入口处再次登记，与父线程 xTaskCreateWithCaps 返回后立即 track 形成双保险：
// - 父线程 track：确保 xTaskCreate 返回后任意时刻外部都能在 runtime 表中看到该任务
//   （否则会出现父线程刚 create、scheduler 还没让任务跑、清理函数已看不到它）
// - 任务自身 TrackSelf：在父线程 track 之前已经命中的极端情况下作为兜底
// app_page_runtime_track_task 内部按 handle 去重，重复调用安全幂等。
inline void TrackSelf(const char *task_name) {
  app_page_runtime_track_task(APP_PAGE_AI_CHAT, task_name,
                              xTaskGetCurrentTaskHandle());
}

void EmitStatus(const char *text) {
  if (s_config.status_cb && text) {
    s_config.status_cb(text, s_config.user_ctx);
  }
}

void EmitMessage(const char *role, const char *text) {
  if (s_config.message_cb && role && text) {
    s_config.message_cb(role, text, s_config.user_ctx);
  }
}

void EmitExitRequest() {
  if (s_config.exit_cb) {
    s_config.exit_cb(s_config.user_ctx);
  }
}

void HandleIncomingJson(const cJSON *root) {
  cJSON *type = cJSON_GetObjectItem(root, "type");
  if (!cJSON_IsString(type)) {
    ESP_LOGW(TAG, "⚠️ 小智 JSON 缺少 type");
    return;
  }

  if (std::strcmp(type->valuestring, "tts") == 0) {
    cJSON *state = cJSON_GetObjectItem(root, "state");
    if (cJSON_IsString(state) && std::strcmp(state->valuestring, "start") == 0) {
      StopCaptureFromEvent("小智开始回答");
      EmitStatus("小智正在回答");
    } else if (cJSON_IsString(state) &&
               std::strcmp(state->valuestring, "stop") == 0) {
      if (s_config.turn_end_cb) s_config.turn_end_cb(s_config.user_ctx);
      bool should_resume = false;
      {
        std::lock_guard<std::mutex> lock(s_mutex);
        should_resume = s_continuous_dialog;
      }
      if (should_resume) {
        EmitStatus("小智回答结束，继续聆听");
        ScheduleResumeAutoListeningFromEvent("回答结束");
      } else {
        EmitStatus("小智回答结束，语音唤醒待机");
        StartWakeDetectionFromEvent("回答结束");
      }
    } else if (cJSON_IsString(state) &&
               std::strcmp(state->valuestring, "sentence_start") == 0) {
      cJSON *text = cJSON_GetObjectItem(root, "text");
      if (cJSON_IsString(text)) {
        EmitMessage("小智", text->valuestring);
      }
    }
  } else if (std::strcmp(type->valuestring, "stt") == 0) {
    cJSON *text = cJSON_GetObjectItem(root, "text");
    if (cJSON_IsString(text)) {
      EmitMessage("我", text->valuestring);
    }
  } else if (std::strcmp(type->valuestring, "llm") == 0) {
    cJSON *emotion = cJSON_GetObjectItem(root, "emotion");
    if (cJSON_IsString(emotion)) {
      if (s_config.emotion_cb) s_config.emotion_cb(emotion->valuestring, s_config.user_ctx);
      ESP_LOGI(TAG, "小智情绪状态: %s", emotion->valuestring);
    }
  } else if (std::strcmp(type->valuestring, "alert") == 0) {
    cJSON *status = cJSON_GetObjectItem(root, "status");
    cJSON *message = cJSON_GetObjectItem(root, "message");
    if (cJSON_IsString(status)) {
      EmitStatus(status->valuestring);
    }
    if (cJSON_IsString(message)) {
      EmitMessage("系统", message->valuestring);
    }
  } else if (std::strcmp(type->valuestring, "system") == 0) {
    cJSON *command = cJSON_GetObjectItem(root, "command");
    if (cJSON_IsString(command)) {
      ESP_LOGW(TAG, "⚠️ 收到小智系统命令，当前页面组件暂不执行: %s",
               command->valuestring);
      EmitMessage("系统", "收到系统命令，当前页面暂不执行。");
    }
  } else {
    ESP_LOGW(TAG, "⚠️ 未处理的小智消息类型: %s", type->valuestring);
  }
}

esp_err_t EnsureProtocolLocked() {
  if (!s_protocol) {
    s_protocol.reset(new xiaozhi::MqttProtocol());
    s_protocol->OnConnected([]() {
      EmitStatus("小智 MQTT 已连接，正在准备语音唤醒");
      EmitMessage("系统", "小智 MQTT 已连接。");
    });
    s_protocol->OnDisconnected([]() {
      EmitStatus("小智 MQTT 已断开");
      EmitMessage("系统", "小智 MQTT 已断开。");
    });
    s_protocol->OnAudioChannelOpened([]() {
      EmitStatus("语音通道已打开，正在聆听");
      EmitMessage("系统", "语音通道已打开。");
    });
    s_protocol->OnAudioChannelClosed(
        [](xiaozhi::AudioChannelCloseReason reason) {
          if (s_stop_requested) {
            return;
          }
          {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_continuous_dialog = false;
            s_next_listen_is_wakeup = false;
            s_next_listen_is_auto = false;
            s_pending_wake_word.clear();
          }
          StopCaptureFromEvent("语音通道关闭");
          if (reason == xiaozhi::AudioChannelCloseReason::kServerGoodbye) {
            ESP_LOGI(TAG, "👋 小智服务端结束会话，请求返回主页");
            EmitStatus("小智已退下，正在返回主页");
            EmitExitRequest();
            StartWakeDetectionFromEvent("服务端结束会话");
          } else {
            ESP_LOGI(TAG, "🛑 小智语音通道关闭，进入语音唤醒待机");
            EmitStatus("语音通道已关闭，语音唤醒待机");
            StartWakeDetectionFromEvent("语音通道关闭");
          }
        });
    s_protocol->OnNetworkError([](const std::string &message) {
      EmitStatus(message.c_str());
      EmitMessage("错误", message.c_str());
    });
    s_protocol->OnIncomingJson([](const cJSON *root) {
      HandleIncomingJson(root);
    });
    s_protocol->OnIncomingAudio([](std::unique_ptr<xiaozhi::AudioPacket> packet) {
      if (packet) {
        std::lock_guard<std::mutex> lock(s_mutex);
        if (s_audio) {
          s_audio->PushIncomingAudio(std::move(packet));
        } else {
          ESP_LOGW(TAG, "⚠️ 收到小智音频包但音频引擎未启动，已丢弃");
        }
      }
    });
  }
  return s_protocol->Start();
}

esp_err_t EnsureAudioLocked() {
  if (!s_protocol) {
    return ESP_ERR_INVALID_STATE;
  }
  if (!s_audio) {
    s_audio.reset(new xiaozhi::AudioEngine());
    esp_err_t ret = s_audio->Start(s_protocol.get());
    if (ret != ESP_OK) {
      ESP_LOGE(TAG, "❌ 小智音频引擎启动失败: %s", esp_err_to_name(ret));
      s_audio.reset();
      return ret;
    }
  }
  (void)s_audio->SetOutputVolume(s_output_volume);
  return ESP_OK;
}

esp_err_t StartWakeDetectionLocked(const char *reason) {
  if (!s_running || s_stop_requested || !s_config_ready || !s_audio) {
    return ESP_ERR_INVALID_STATE;
  }
  esp_err_t ret = s_audio->StartWakeDetection(WakeDetectedFromAudio);
  if (ret == ESP_OK) {
    ESP_LOGI(TAG, "🎤 小智语音唤醒待机已开启: %s", reason ? reason : "未知");
  } else {
    ESP_LOGW(TAG, "⚠️ 小智语音唤醒待机开启失败: %s", esp_err_to_name(ret));
  }
  return ret;
}

void StartWakeDetectionFromEvent(const char *reason) {
  std::lock_guard<std::mutex> lock(s_mutex);
  if (!s_running || s_stop_requested || !s_config_ready) {
    return;
  }
  if (!s_audio) {
    esp_err_t audio_ret = EnsureAudioLocked();
    if (audio_ret != ESP_OK) {
      ESP_LOGW(TAG, "⚠️ 语音唤醒恢复时音频引擎不可用: %s",
               esp_err_to_name(audio_ret));
      return;
    }
  }
  (void)StartWakeDetectionLocked(reason);
}

void ScheduleResumeAutoListeningFromEvent(const char *reason) {
  bool need_fallback = false;
  std::string *reason_copy = nullptr;
  {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!s_running || s_stop_requested || !s_config_ready) {
      return;
    }
    s_continuous_dialog = true;
    if (s_resume_task) {
      ESP_LOGI(TAG, "🔄 小智连续聆听恢复任务已存在: %s",
               reason ? reason : "未知");
      return;
    }

    reason_copy = new (std::nothrow) std::string(reason ? reason : "未知");
    if (!reason_copy) {
      ESP_LOGE(TAG, "❌ 小智连续聆听恢复参数分配失败");
      s_continuous_dialog = false;
      need_fallback = true;
    } else {
      BaseType_t ok = xTaskCreateWithCaps(
          ResumeListeningTask, "xz_resume", 4096, reason_copy, 5,
          &s_resume_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (ok != pdPASS) {
        delete reason_copy;
        reason_copy = nullptr;
        s_resume_task = nullptr;
        s_continuous_dialog = false;
        need_fallback = true;
        ESP_LOGE(TAG, "❌ 小智连续聆听恢复任务创建失败");
      }
    }
  }

  // 🧵 父线程立即登记，闭合"xTaskCreate 返回到任务自身 TrackSelf 之前"的窗口
  TaskHandle_t resume_handle = nullptr;
  {
    std::lock_guard<std::mutex> lock(s_mutex);
    resume_handle = s_resume_task;
  }
  if (resume_handle) {
    app_page_runtime_track_task(APP_PAGE_AI_CHAT, "xz_resume", resume_handle);
  }

  if (need_fallback) {
    EmitStatus("继续聆听失败，语音唤醒待机");
    StartWakeDetectionFromEvent("连续聆听失败");
  }
}

void ResumeListeningTask(void *arg) {
  TrackSelf("xz_resume");
  char reason_text[64] = "未知";
  std::string *reason_arg = static_cast<std::string *>(arg);
  if (reason_arg && !reason_arg->empty()) {
    std::strncpy(reason_text, reason_arg->c_str(), sizeof(reason_text) - 1);
    reason_text[sizeof(reason_text) - 1] = '\0';
  }
  delete reason_arg;

  ESP_LOGI(TAG, "⏳ 小智连续聆听延迟恢复: %s", reason_text);
  vTaskDelay(pdMS_TO_TICKS(kContinuousResumeDelayMs));

  esp_err_t ret = ESP_ERR_INVALID_STATE;
  for (int i = 0; i < kContinuousResumeRetryCount; ++i) {
    bool can_resume = false;
    {
      std::lock_guard<std::mutex> lock(s_mutex);
      can_resume =
          s_running && !s_stop_requested && s_config_ready && s_continuous_dialog;
    }
    if (!can_resume) {
      std::lock_guard<std::mutex> lock(s_mutex);
      if (s_resume_task == xTaskGetCurrentTaskHandle()) {
        s_resume_task = nullptr;
      }
      ESP_LOGI(TAG, "🛑 小智连续聆听恢复已取消");
      DeleteCurrentTask();
      return;
    }

    ret = StartListeningTask(true, false);
    if (ret == ESP_OK) {
      break;
    }
    if (ret != ESP_ERR_INVALID_STATE) {
      break;
    }
    ESP_LOGW(TAG, "⚠️ 小智连续聆听等待任务空闲 %d/%d", i + 1,
             kContinuousResumeRetryCount);
    vTaskDelay(pdMS_TO_TICKS(kContinuousResumeRetryDelayMs));
  }

  bool need_fallback = ret != ESP_OK;
  {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_resume_task == xTaskGetCurrentTaskHandle()) {
      s_resume_task = nullptr;
    }
    if (need_fallback) {
      s_continuous_dialog = false;
    }
  }

  if (need_fallback) {
    ESP_LOGW(TAG, "⚠️ 小智连续聆听恢复失败，恢复唤醒待机: %s",
             esp_err_to_name(ret));
    EmitStatus("继续聆听失败，语音唤醒待机");
    StartWakeDetectionFromEvent("连续聆听失败");
  } else {
    ESP_LOGI(TAG, "🎤 小智连续对话已恢复聆听: %s", reason_text);
  }

  DeleteCurrentTask();
}

void StopTask(void *arg) {
  (void)arg;
  TrackSelf("xz_stop");
  ESP_LOGI(TAG, "🧹 小智异步停止任务启动");
  xiaozhi_chat_component_stop();
  if (s_stop_task == xTaskGetCurrentTaskHandle()) {
    s_stop_task = nullptr;
  }
  ESP_LOGI(TAG, "✅ 小智异步停止任务完成");
  DeleteCurrentTask();
}

void StopCaptureFromEvent(const char *reason) {
  std::lock_guard<std::mutex> lock(s_mutex);
  if (s_audio) {
    s_audio->StopCapture();
    ESP_LOGI(TAG, "🛑 小智录音已停止: %s", reason ? reason : "未知");
  }
}

void WakeDetectedFromAudio(const std::string &wake_word) {
  if (!s_running || s_stop_requested || !s_config_ready) {
    return;
  }
  ESP_LOGI(TAG, "🎤 小智语音唤醒触发，准备进入自动聆听");
  EmitStatus("语音唤醒已触发，正在聆听");
  EmitMessage("系统", "语音唤醒已触发。");
  {
    std::lock_guard<std::mutex> lock(s_mutex);
    s_next_listen_is_wakeup = true;
    s_pending_wake_word = wake_word.empty() ? "你好小智" : wake_word;
  }
  esp_err_t ret = xiaozhi_chat_component_start_listening();
  if (ret != ESP_OK) {
    ESP_LOGW(TAG, "⚠️ 语音唤醒后进入聆听失败: %s", esp_err_to_name(ret));
    StartWakeDetectionFromEvent("唤醒失败恢复");
  }
}

void TalkTask(void *arg) {
  (void)arg;
  TrackSelf("xz_talk");
  ESP_LOGI(TAG, "🎤 小智聆听任务启动");
  esp_err_t ret = ESP_OK;
  bool auto_mode = false;
  bool wakeup_mode = false;
  std::string wake_word;
  {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!s_running || s_stop_requested) {
      s_talk_task = nullptr;
      DeleteCurrentTask();
      return;
    }
    wakeup_mode = s_next_listen_is_wakeup;
    auto_mode = s_next_listen_is_auto || wakeup_mode;
    s_next_listen_is_wakeup = false;
    s_next_listen_is_auto = false;
    wake_word = s_pending_wake_word.empty() ? "你好小智" : s_pending_wake_word;
    s_pending_wake_word.clear();
    ret = EnsureProtocolLocked();
    if (ret == ESP_OK && s_protocol && !s_protocol->IsAudioChannelOpen()) {
      EmitStatus("正在打开小智语音通道");
      ret = s_protocol->OpenAudioChannel();
    }
    if (ret == ESP_OK) {
      ret = EnsureAudioLocked();
    }
    if (ret == ESP_OK && s_protocol && wakeup_mode) {
      esp_err_t detect_ret = s_protocol->SendWakeWordDetected(wake_word);
      if (detect_ret != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ 小智唤醒词命中上报失败: %s",
                 esp_err_to_name(detect_ret));
      } else {
        ESP_LOGI(TAG, "🎤 小智唤醒词命中已上报: %s", wake_word.c_str());
      }
    }
    if (ret == ESP_OK && s_protocol) {
      ret = s_protocol->SendStartListening(
          auto_mode ? xiaozhi::ListeningMode::kAuto
                    : xiaozhi::ListeningMode::kManual);
    }
    if (ret == ESP_OK && s_audio) {
      ret = s_audio->StartCapture();
    }
  }

  if (ret == ESP_OK) {
    {
      std::lock_guard<std::mutex> lock(s_mutex);
      s_continuous_dialog = true;
    }
    EmitStatus("正在聆听，请说话");
    EmitMessage("系统", wakeup_mode ? "已进入语音唤醒聆听模式。"
                         : auto_mode ? "已进入点按唤醒聆听模式。"
                                     : "已进入手动聆听模式。");
  } else {
    {
      std::lock_guard<std::mutex> lock(s_mutex);
      if (auto_mode) {
        s_continuous_dialog = false;
      }
    }
    std::string text = "开始聆听失败: ";
    text += esp_err_to_name(ret);
    EmitStatus(text.c_str());
    EmitMessage("错误", text.c_str());
    ESP_LOGW(TAG, "⚠️ %s", text.c_str());
  }

  s_talk_task = nullptr;
  DeleteCurrentTask();
}

void ActivationTask(void *arg) {
  (void)arg;
  TrackSelf("xz_activate");
  ESP_LOGI(TAG, "🚀 小智激活/配置任务启动");
  EmitStatus("正在获取小智服务配置");

  xiaozhi::OtaClient ota;
  xiaozhi::OtaCheckResult result;
  esp_err_t ret = ota.CheckVersion(&result);
  if (s_stop_requested) {
    ESP_LOGI(TAG, "🧹 小智配置任务收到停止请求");
    s_ota_task = nullptr;
    DeleteCurrentTask();
    return;
  }

  if (ret != ESP_OK) {
    std::string text = "小智配置获取失败: ";
    text += esp_err_to_name(ret);
    ESP_LOGW(TAG, "⚠️ %s", text.c_str());
    EmitStatus(text.c_str());
    EmitMessage("系统", text.c_str());
    s_ota_task = nullptr;
    DeleteCurrentTask();
    return;
  }

  if (result.activation_code) {
    std::string code_text = "请在小智后台输入激活码: ";
    code_text += result.code;
    EmitStatus(code_text.c_str());
    EmitMessage("激活", code_text.c_str());
    if (!result.message.empty()) {
      EmitMessage("激活", result.message.c_str());
    }
  }

  if (result.activation_challenge) {
    EmitStatus("等待小智设备激活");
    for (int i = 0; i < 10 && !s_stop_requested; ++i) {
      ESP_LOGI(TAG, "🔐 小智激活轮询 %d/10", i + 1);
      ret = ota.Activate(result);
      if (ret == ESP_OK) {
        EmitStatus("小智设备激活成功，正在重新获取服务配置");
        EmitMessage("系统", "小智设备激活成功。");
        ret = ota.CheckVersion(&result);
        break;
      }
      vTaskDelay(pdMS_TO_TICKS(ret == ESP_ERR_TIMEOUT ? 3000 : 10000));
    }
  }

  if (s_stop_requested) {
    ESP_LOGI(TAG, "🧹 小智配置任务退出前收到停止请求");
  } else if (ret == ESP_OK && result.mqtt_config) {
    EmitStatus("小智服务配置已就绪，正在连接 MQTT");
    ESP_LOGI(TAG, "✅ 小智 MQTT 配置已就绪，准备启动协议");
    esp_err_t wake_ret = ESP_OK;
    {
      std::lock_guard<std::mutex> lock(s_mutex);
      ret = EnsureProtocolLocked();
      if (ret == ESP_OK) {
        s_config_ready = true;
        wake_ret = EnsureAudioLocked();
        if (wake_ret == ESP_OK) {
          wake_ret = StartWakeDetectionLocked("配置完成");
        }
      }
    }
    if (ret == ESP_OK && wake_ret == ESP_OK) {
      EmitStatus("小智协议已就绪，语音唤醒待机");
      EmitMessage("系统", "小智协议已就绪，语音唤醒待机。");
    } else if (ret == ESP_OK) {
      std::string text = "语音唤醒初始化失败: ";
      text += esp_err_to_name(wake_ret);
      EmitStatus(text.c_str());
      EmitMessage("错误", text.c_str());
      ESP_LOGW(TAG, "⚠️ %s", text.c_str());
    } else {
      std::string text = "小智协议启动失败: ";
      text += esp_err_to_name(ret);
      EmitStatus(text.c_str());
      EmitMessage("错误", text.c_str());
    }
  } else if (ret == ESP_OK && result.websocket_config) {
    EmitStatus("小智 WebSocket 配置已保存，等待语音通道接入");
    EmitMessage("系统", "小智 WebSocket 配置已保存。");
    ESP_LOGI(TAG, "✅ 小智 WebSocket 配置已就绪");
  } else {
    EmitStatus("小智配置缺少可用协议");
    EmitMessage("系统", "小智 OTA 未返回 MQTT 或 WebSocket 配置。");
    ESP_LOGW(TAG, "⚠️ 小智 OTA 未返回可用协议配置");
  }

  s_ota_task = nullptr;
  DeleteCurrentTask();
}

esp_err_t StartListeningTask(bool auto_listen, bool busy_ok) {
  std::lock_guard<std::mutex> lock(s_mutex);
  if (!s_running) {
    ESP_LOGW(TAG, "⚠️ 小智组件未运行，不能开始聆听");
    s_next_listen_is_wakeup = false;
    s_next_listen_is_auto = false;
    s_pending_wake_word.clear();
    return ESP_ERR_INVALID_STATE;
  }
  if (s_talk_task) {
    ESP_LOGW(TAG, "⚠️ 小智聆听任务已在运行");
    if (busy_ok) {
      s_next_listen_is_wakeup = false;
      s_next_listen_is_auto = false;
      s_pending_wake_word.clear();
      return ESP_OK;
    }
    return ESP_ERR_INVALID_STATE;
  }
  if (!s_config_ready) {
    ESP_LOGW(TAG, "⚠️ 小智配置尚未就绪，暂不进入聆听");
    EmitStatus("小智配置尚未就绪，请等待配置完成");
    EmitMessage("系统", "小智配置尚未就绪，已阻止本次聆听。");
    s_next_listen_is_wakeup = false;
    s_next_listen_is_auto = false;
    s_pending_wake_word.clear();
    return ESP_ERR_INVALID_STATE;
  }

  if (auto_listen) {
    s_next_listen_is_auto = true;
  }

  BaseType_t ok = xTaskCreateWithCaps(
      TalkTask, "xz_talk", 8192, nullptr, 5, &s_talk_task,
      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (ok != pdPASS) {
    s_talk_task = nullptr;
    s_next_listen_is_wakeup = false;
    s_next_listen_is_auto = false;
    s_pending_wake_word.clear();
    ESP_LOGE(TAG, "❌ 小智聆听任务创建失败");
    return ESP_ERR_NO_MEM;
  }
  // 🧵 父线程立即登记，闭合"xTaskCreate 返回到任务 TrackSelf 之前"的窗口
  app_page_runtime_track_task(APP_PAGE_AI_CHAT, "xz_talk", s_talk_task);
  return ESP_OK;
}

}  // namespace

extern "C" esp_err_t xiaozhi_chat_component_start(
    const xiaozhi_chat_component_config_t *config) {
  if (s_running) {
    ESP_LOGW(TAG, "⚠️ 小智对话组件已启动，跳过重复启动");
    return ESP_OK;
  }
  if (!config) {
    ESP_LOGE(TAG, "❌ 小智对话组件启动参数为空");
    return ESP_ERR_INVALID_ARG;
  }

  // 🧩 页面进入时启动小智配置任务，退出页面时按生命周期释放。
  std::memset(&s_config, 0, sizeof(s_config));
  s_config = *config;
  s_running = true;
  s_config_ready = false;
  s_stop_requested = false;
  s_next_listen_is_wakeup = false;
  s_pending_wake_word.clear();
  s_next_listen_is_auto = false;
  s_continuous_dialog = false;

  ESP_LOGI(TAG, "✅ 小智对话组件生命周期已启动");
  EmitStatus("小智组件已启动，正在准备服务配置");
  EmitMessage("系统", "小智组件生命周期已启动。");

  BaseType_t ok =
      xTaskCreateWithCaps(ActivationTask, "xz_activate", 8192, nullptr, 4,
                          &s_ota_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (ok != pdPASS) {
    ESP_LOGE(TAG, "❌ 小智配置任务创建失败");
    s_running = false;
    std::memset(&s_config, 0, sizeof(s_config));
    return ESP_ERR_NO_MEM;
  }
  // 🧵 父线程立即登记，闭合"xTaskCreate 返回到任务 TrackSelf 之前"的窗口
  app_page_runtime_track_task(APP_PAGE_AI_CHAT, "xz_activate", s_ota_task);

  return ESP_OK;
}

extern "C" void xiaozhi_chat_component_stop(void) {
  if (!s_running) {
    return;
  }

  s_stop_requested = true;
  s_config_ready = false;
  s_next_listen_is_wakeup = false;
  s_next_listen_is_auto = false;
  s_continuous_dialog = false;
  s_pending_wake_word.clear();
  ESP_LOGI(TAG, "🧹 小智对话组件收到停止请求，正在释放协议资源");

  // 🔓 锁内仅做指针转移，把销毁推到锁外执行。
  // 防止 s_protocol->Stop() / s_audio->Stop() 内部阻塞等待网络回调线程退出，
  // 而该回调线程又需要 s_mutex（OnIncomingAudio 等 lambda）造成死锁。
  std::unique_ptr<xiaozhi::AudioEngine> audio_to_stop;
  std::unique_ptr<xiaozhi::MqttProtocol> protocol_to_stop;
  {
    std::lock_guard<std::mutex> lock(s_mutex);
    audio_to_stop = std::move(s_audio);
    protocol_to_stop = std::move(s_protocol);
  }

  if (audio_to_stop) {
    audio_to_stop->Stop();
    audio_to_stop.reset();
  }
  if (protocol_to_stop) {
    protocol_to_stop->Stop();
    protocol_to_stop.reset();
  }
  s_running = false;
}

extern "C" void xiaozhi_chat_component_stop_async(void) {
  if (!s_running) {
    return;
  }
  s_stop_requested = true;
  if (s_stop_task) {
    ESP_LOGI(TAG, "🧹 小智异步停止任务已在运行");
    return;
  }

  // 停止任务会调用 srmodel_mmap_deinit → spi_flash_munmap，
  // 该路径需要禁用 cache，栈必须在内部 RAM 中。
  BaseType_t ok = xTaskCreateWithCaps(
      StopTask, "xz_stop", 8192, nullptr, 5, &s_stop_task,
      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (ok != pdPASS) {
    s_stop_task = nullptr;
    ESP_LOGW(TAG, "⚠️ 小智异步停止任务创建失败，改为同步释放");
    xiaozhi_chat_component_stop();
    return;
  }
  // 🧵 父线程立即登记，闭合"xTaskCreate 返回到任务 TrackSelf 之前"的窗口
  app_page_runtime_track_task(APP_PAGE_AI_CHAT, "xz_stop", s_stop_task);
}

extern "C" bool xiaozhi_chat_component_is_running(void) {
  return s_running;
}

extern "C" esp_err_t xiaozhi_chat_component_set_volume(int volume) {
  if (volume < 0 || volume > 100) return ESP_ERR_INVALID_ARG;
  std::lock_guard<std::mutex> lock(s_mutex);
  s_output_volume = volume;
  return s_audio ? s_audio->SetOutputVolume(volume) : ESP_OK;
}

extern "C" esp_err_t xiaozhi_chat_component_start_listening(void) {
  return StartListeningTask(false);
}

extern "C" esp_err_t xiaozhi_chat_component_start_auto_listening(void) {
  return StartListeningTask(true);
}

extern "C" void xiaozhi_chat_component_stop_listening(void) {
  std::lock_guard<std::mutex> lock(s_mutex);
  s_next_listen_is_wakeup = false;
  s_next_listen_is_auto = false;
  s_pending_wake_word.clear();
  if (s_audio) {
    s_audio->StopCapture();
  }
  if (s_protocol && s_protocol->IsAudioChannelOpen()) {
    (void)s_protocol->SendStopListening();
    ESP_LOGI(TAG, "🛑 已发送小智停止聆听");
    EmitStatus("已停止聆听，等待小智回答");
  }
}

extern "C" esp_err_t xiaozhi_chat_component_abort_speaking(void) {
  std::lock_guard<std::mutex> lock(s_mutex);
  s_next_listen_is_wakeup = false;
  s_next_listen_is_auto = false;
  s_continuous_dialog = false;
  s_pending_wake_word.clear();
  if (!s_running || !s_config_ready || !s_protocol) {
    ESP_LOGW(TAG, "⚠️ 小智未就绪，不能打断回答");
    return ESP_ERR_INVALID_STATE;
  }

  if (s_audio) {
    s_audio->StopCapture();
    s_audio->AbortPlayback();
  }
  esp_err_t ret = s_protocol->SendAbort();
  if (ret != ESP_OK) {
    ESP_LOGW(TAG, "⚠️ 小智打断回答发送失败: %s", esp_err_to_name(ret));
    return ret;
  }

  ESP_LOGI(TAG, "🛑 已发送小智打断回答");
  EmitStatus("已打断回答，语音唤醒待机");
  if (s_audio) {
    (void)StartWakeDetectionLocked("打断回答");
  }
  return ESP_OK;
}
