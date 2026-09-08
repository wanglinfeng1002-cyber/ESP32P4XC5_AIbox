// -*- coding: utf-8 -*-
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "cJSON.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "mbedtls/aes.h"
#include "mqtt_client.h"

namespace xiaozhi {

struct AudioPacket {
  int sample_rate = 0;
  int frame_duration = 0;
  uint32_t timestamp = 0;
  std::vector<uint8_t> payload;
};

enum class ListeningMode {
  kManual,
  kAuto,
  kRealtime,
};

enum class AudioChannelCloseReason {
  kLocalRequest,
  kServerGoodbye,
};

class MqttProtocol {
 public:
  using JsonCallback = std::function<void(const cJSON *root)>;
  using AudioCallback = std::function<void(std::unique_ptr<AudioPacket> packet)>;
  using StateCallback = std::function<void()>;
  using AudioChannelClosedCallback =
      std::function<void(AudioChannelCloseReason reason)>;
  using ErrorCallback = std::function<void(const std::string &message)>;

  MqttProtocol();
  ~MqttProtocol();

  MqttProtocol(const MqttProtocol &) = delete;
  MqttProtocol &operator=(const MqttProtocol &) = delete;

  esp_err_t Start();
  void Stop();

  esp_err_t OpenAudioChannel();
  void CloseAudioChannel(
      bool send_goodbye = true,
      AudioChannelCloseReason reason = AudioChannelCloseReason::kLocalRequest);
  bool IsConnected() const;
  bool IsAudioChannelOpen() const;

  esp_err_t SendAudio(std::unique_ptr<AudioPacket> packet);
  esp_err_t SendWakeWordDetected(const std::string &wake_word);
  esp_err_t SendStartListening(ListeningMode mode);
  esp_err_t SendStopListening();
  esp_err_t SendAbort();

  void OnIncomingJson(JsonCallback callback);
  void OnIncomingAudio(AudioCallback callback);
  void OnConnected(StateCallback callback);
  void OnDisconnected(StateCallback callback);
  void OnAudioChannelOpened(StateCallback callback);
  void OnAudioChannelClosed(AudioChannelClosedCallback callback);
  void OnNetworkError(ErrorCallback callback);

 private:
  static constexpr EventBits_t kMqttConnectedBit = BIT0;
  static constexpr EventBits_t kMqttFailedBit = BIT1;
  static constexpr EventBits_t kServerHelloBit = BIT2;

  esp_mqtt_client_handle_t client_ = nullptr;
  EventGroupHandle_t events_ = nullptr;
  TaskHandle_t udp_rx_task_ = nullptr;
  mutable std::mutex mutex_;
  mbedtls_aes_context aes_ctx_;
  bool aes_ready_ = false;
  bool started_ = false;
  bool connected_ = false;
  bool udp_rx_running_ = false;
  int udp_socket_ = -1;
  int keepalive_seconds_ = 240;
  int server_sample_rate_ = 24000;
  int server_frame_duration_ = 60;
  uint32_t local_sequence_ = 0;
  uint32_t remote_sequence_ = 0;
  std::string mqtt_uri_;
  std::string client_id_;
  std::string username_;
  std::string password_;
  std::string publish_topic_;
  std::string subscribe_topic_;
  std::string session_id_;
  std::string udp_server_;
  std::string aes_nonce_;
  uint16_t udp_port_ = 0;
  std::string partial_topic_;
  std::string partial_payload_;

  JsonCallback incoming_json_cb_;
  AudioCallback incoming_audio_cb_;
  StateCallback connected_cb_;
  StateCallback disconnected_cb_;
  StateCallback audio_opened_cb_;
  AudioChannelClosedCallback audio_closed_cb_;
  ErrorCallback error_cb_;

  esp_err_t LoadConfig();
  esp_err_t SendText(const std::string &text);
  esp_err_t SendHello();
  void HandleMqttEvent(esp_event_base_t base, int32_t event_id, void *event);
  void HandleMqttData(const esp_mqtt_event_t *event);
  void HandleJsonPayload(const std::string &payload);
  esp_err_t ParseServerHello(const cJSON *root);
  esp_err_t ConnectUdpSocket();
  static void UdpRxTaskEntry(void *arg);
  void UdpRxTask();
  void CloseUdpSocketLocked();
  void WaitUdpTaskExit();
  void SetError(const std::string &message);
};

}  // namespace xiaozhi
