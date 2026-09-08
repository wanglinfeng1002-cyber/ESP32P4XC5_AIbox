// -*- coding: utf-8 -*-
#include "xiaozhi_mqtt_protocol.h"

#include <cstring>

#include "app_page_runtime.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/task.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "xiaozhi_settings.h"

static const char *TAG = "xz_mqtt";
static constexpr int kMqttConnectTimeoutMs = 12000;
static constexpr int kServerHelloTimeoutMs = 10000;
static constexpr int kUdpRxBufferSize = 4096;
static constexpr int kOpusFrameDurationMs = 60;

namespace xiaozhi {
namespace {

bool StartsWith(const std::string &value, const char *prefix) {
  return value.rfind(prefix, 0) == 0;
}

std::string BuildMqttUri(const std::string &endpoint) {
  if (StartsWith(endpoint, "mqtt://") || StartsWith(endpoint, "mqtts://")) {
    return endpoint;
  }

  int port = 8883;
  const size_t pos = endpoint.rfind(':');
  if (pos != std::string::npos && pos + 1 < endpoint.size()) {
    port = std::atoi(endpoint.c_str() + pos + 1);
  }

  std::string uri = (port == 8883) ? "mqtts://" : "mqtt://";
  uri += endpoint;
  if (pos == std::string::npos) {
    uri += ":8883";
  }
  return uri;
}

uint8_t CharToHex(char c) {
  if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
  if (c >= 'A' && c <= 'F') return (uint8_t)(c - 'A' + 10);
  if (c >= 'a' && c <= 'f') return (uint8_t)(c - 'a' + 10);
  return 0;
}

std::string DecodeHexString(const std::string &hex) {
  std::string decoded;
  decoded.reserve(hex.size() / 2);
  for (size_t i = 0; i + 1 < hex.size(); i += 2) {
    char byte = (char)((CharToHex(hex[i]) << 4) | CharToHex(hex[i + 1]));
    decoded.push_back(byte);
  }
  return decoded;
}

const char *ListeningModeName(ListeningMode mode) {
  switch (mode) {
    case ListeningMode::kRealtime:
      return "realtime";
    case ListeningMode::kAuto:
      return "auto";
    case ListeningMode::kManual:
    default:
      return "manual";
  }
}

}  // namespace

MqttProtocol::MqttProtocol() {
  events_ = xEventGroupCreate();
  mbedtls_aes_init(&aes_ctx_);
}

MqttProtocol::~MqttProtocol() {
  Stop();
  if (events_) {
    vEventGroupDelete(events_);
    events_ = nullptr;
  }
  if (aes_ready_) {
    mbedtls_aes_free(&aes_ctx_);
    aes_ready_ = false;
  }
}

esp_err_t MqttProtocol::LoadConfig() {
  Settings settings("mqtt", false);
  const std::string endpoint = settings.GetString("endpoint");
  client_id_ = settings.GetString("client_id");
  username_ = settings.GetString("username");
  password_ = settings.GetString("password");
  publish_topic_ = settings.GetString("publish_topic");
  subscribe_topic_ = settings.GetString("subscribe_topic");
  if (subscribe_topic_ == "null") {
    subscribe_topic_.clear();
  }
  keepalive_seconds_ = settings.GetInt("keepalive", 240);

  if (endpoint.empty() || client_id_.empty() || publish_topic_.empty()) {
    ESP_LOGW(TAG,
             "⚠️ MQTT 配置不完整 endpoint=%d client_id=%d publish_topic=%d",
             endpoint.empty() ? 0 : 1, client_id_.empty() ? 0 : 1,
             publish_topic_.empty() ? 0 : 1);
    return ESP_ERR_INVALID_STATE;
  }

  mqtt_uri_ = BuildMqttUri(endpoint);
  ESP_LOGI(TAG, "📡 小智 MQTT 配置: uri=%s keepalive=%d pub=%s sub=%s",
           mqtt_uri_.c_str(), keepalive_seconds_, publish_topic_.c_str(),
           subscribe_topic_.empty() ? "(自动)" : subscribe_topic_.c_str());
  return ESP_OK;
}

esp_err_t MqttProtocol::Start() {
  esp_err_t ret = ESP_OK;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (started_) {
      return ESP_OK;
    }

    ret = LoadConfig();
    if (ret != ESP_OK) {
      SetError("小智 MQTT 配置不完整，请先完成 OTA 配置。");
      return ret;
    }

    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = mqtt_uri_.c_str();
    cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.credentials.client_id = client_id_.c_str();
    cfg.credentials.username = username_.c_str();
    cfg.credentials.authentication.password = password_.c_str();
    cfg.session.keepalive = keepalive_seconds_;
    cfg.network.timeout_ms = 12000;
    cfg.network.reconnect_timeout_ms = 8000;
    cfg.network.disable_auto_reconnect = false;
    cfg.task.priority = 5;
    cfg.task.stack_size = 4096;
    cfg.buffer.size = 2048;
    cfg.buffer.out_size = 2048;

    client_ = esp_mqtt_client_init(&cfg);
    if (!client_) {
      ESP_LOGE(TAG, "❌ 创建小智 MQTT 客户端失败");
      SetError("小智 MQTT 客户端创建失败。");
      return ESP_FAIL;
    }

    esp_mqtt_client_register_event(
        client_, MQTT_EVENT_ANY,
        [](void *handler_args, esp_event_base_t base, int32_t event_id,
           void *event_data) {
          static_cast<MqttProtocol *>(handler_args)
              ->HandleMqttEvent(base, event_id, event_data);
        },
        this);

    xEventGroupClearBits(events_, kMqttConnectedBit | kMqttFailedBit);
    ESP_LOGI(TAG, "🔌 开始连接小智 MQTT");
    ret = esp_mqtt_client_start(client_);
    if (ret != ESP_OK) {
      ESP_LOGE(TAG, "❌ 小智 MQTT start 失败: %s", esp_err_to_name(ret));
      esp_mqtt_client_destroy(client_);
      client_ = nullptr;
      SetError("小智 MQTT 任务启动失败。");
      return ret;
    }

    started_ = true;
  }

  EventBits_t bits = xEventGroupWaitBits(
      events_, kMqttConnectedBit | kMqttFailedBit, pdFALSE, pdFALSE,
      pdMS_TO_TICKS(kMqttConnectTimeoutMs));
  if (!(bits & kMqttConnectedBit)) {
    ESP_LOGW(TAG, "⚠️ 小智 MQTT 连接等待超时");
    SetError("小智 MQTT 连接超时。");
    return ESP_ERR_TIMEOUT;
  }
  return ESP_OK;
}

void MqttProtocol::Stop() {
  CloseAudioChannel(false);
  esp_mqtt_client_handle_t client = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    client = client_;
    client_ = nullptr;
    started_ = false;
    connected_ = false;
    partial_topic_.clear();
    partial_payload_.clear();
    session_id_.clear();
  }
  if (client) {
    ESP_LOGI(TAG, "🧹 停止小智 MQTT 客户端");
    esp_mqtt_client_stop(client);
    esp_mqtt_client_destroy(client);
  }
}

bool MqttProtocol::IsConnected() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return connected_;
}

bool MqttProtocol::IsAudioChannelOpen() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return udp_socket_ >= 0 && !session_id_.empty();
}

esp_err_t MqttProtocol::SendText(const std::string &text) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!client_ || !connected_ || publish_topic_.empty()) {
    return ESP_ERR_INVALID_STATE;
  }
  int msg_id = esp_mqtt_client_publish(client_, publish_topic_.c_str(),
                                       text.data(), text.size(), 0, 0);
  if (msg_id < 0) {
    ESP_LOGE(TAG, "❌ 发布小智 MQTT 消息失败");
    return ESP_FAIL;
  }
  return ESP_OK;
}

esp_err_t MqttProtocol::SendHello() {
  cJSON *root = cJSON_CreateObject();
  cJSON_AddStringToObject(root, "type", "hello");
  cJSON_AddNumberToObject(root, "version", 3);
  cJSON_AddStringToObject(root, "transport", "udp");

  cJSON *features = cJSON_CreateObject();
  cJSON_AddBoolToObject(features, "mcp", true);
  cJSON_AddItemToObject(root, "features", features);

  cJSON *audio = cJSON_CreateObject();
  cJSON_AddStringToObject(audio, "format", "opus");
  cJSON_AddNumberToObject(audio, "sample_rate", 16000);
  cJSON_AddNumberToObject(audio, "channels", 1);
  cJSON_AddNumberToObject(audio, "frame_duration", kOpusFrameDurationMs);
  cJSON_AddItemToObject(root, "audio_params", audio);

  char *json = cJSON_PrintUnformatted(root);
  std::string payload = json ? json : "";
  cJSON_free(json);
  cJSON_Delete(root);
  return SendText(payload);
}

esp_err_t MqttProtocol::OpenAudioChannel() {
  if (!IsConnected()) {
    esp_err_t ret = Start();
    if (ret != ESP_OK) {
      return ret;
    }
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    CloseUdpSocketLocked();
    session_id_.clear();
    local_sequence_ = 0;
    remote_sequence_ = 0;
    xEventGroupClearBits(events_, kServerHelloBit);
  }

  esp_err_t ret = SendHello();
  if (ret != ESP_OK) {
    SetError("发送小智 hello 失败。");
    return ret;
  }

  EventBits_t bits = xEventGroupWaitBits(events_, kServerHelloBit, pdFALSE,
                                         pdFALSE,
                                         pdMS_TO_TICKS(kServerHelloTimeoutMs));
  if (!(bits & kServerHelloBit)) {
    ESP_LOGE(TAG, "❌ 等待小智 server hello 超时");
    SetError("小智 server hello 超时。");
    return ESP_ERR_TIMEOUT;
  }

  ret = ConnectUdpSocket();
  if (ret != ESP_OK) {
    SetError("小智 UDP 音频通道创建失败。");
    return ret;
  }

  if (audio_opened_cb_) {
    audio_opened_cb_();
  }
  return ESP_OK;
}

void MqttProtocol::CloseAudioChannel(bool send_goodbye,
                                     AudioChannelCloseReason reason) {
  std::string goodbye;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (send_goodbye && !session_id_.empty()) {
      goodbye = "{\"session_id\":\"" + session_id_ + "\",\"type\":\"goodbye\"}";
    }
    CloseUdpSocketLocked();
    session_id_.clear();
  }
  WaitUdpTaskExit();
  if (!goodbye.empty()) {
    (void)SendText(goodbye);
  }
  if (audio_closed_cb_) {
    audio_closed_cb_(reason);
  }
}

esp_err_t MqttProtocol::SendStartListening(ListeningMode mode) {
  std::string session;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    session = session_id_;
  }
  std::string json = "{\"session_id\":\"" + session +
                     "\",\"type\":\"listen\",\"state\":\"start\",\"mode\":\"";
  json += ListeningModeName(mode);
  json += "\"}";
  return SendText(json);
}

esp_err_t MqttProtocol::SendWakeWordDetected(const std::string &wake_word) {
  std::string session;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    session = session_id_;
  }
  std::string json = "{\"session_id\":\"" + session +
                     "\",\"type\":\"listen\",\"state\":\"detect\",\"text\":\"" +
                     wake_word + "\"}";
  return SendText(json);
}

esp_err_t MqttProtocol::SendStopListening() {
  std::string session;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    session = session_id_;
  }
  return SendText("{\"session_id\":\"" + session +
                  "\",\"type\":\"listen\",\"state\":\"stop\"}");
}

esp_err_t MqttProtocol::SendAbort() {
  std::string session;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    session = session_id_;
  }
  return SendText("{\"session_id\":\"" + session + "\",\"type\":\"abort\"}");
}

esp_err_t MqttProtocol::SendAudio(std::unique_ptr<AudioPacket> packet) {
  if (!packet || packet->payload.empty()) {
    return ESP_ERR_INVALID_ARG;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  if (udp_socket_ < 0 || !aes_ready_ || aes_nonce_.size() != 16) {
    return ESP_ERR_INVALID_STATE;
  }

  std::string nonce(aes_nonce_);
  *(uint16_t *)&nonce[2] = htons((uint16_t)packet->payload.size());
  *(uint32_t *)&nonce[8] = htonl(packet->timestamp);
  *(uint32_t *)&nonce[12] = htonl(++local_sequence_);

  std::vector<uint8_t> encrypted(nonce.size() + packet->payload.size());
  std::memcpy(encrypted.data(), nonce.data(), nonce.size());
  size_t nc_off = 0;
  uint8_t stream_block[16] = {0};
  int ret = mbedtls_aes_crypt_ctr(
      &aes_ctx_, packet->payload.size(), &nc_off,
      reinterpret_cast<uint8_t *>(nonce.data()), stream_block,
      packet->payload.data(), encrypted.data() + nonce.size());
  if (ret != 0) {
    ESP_LOGE(TAG, "❌ 小智音频包加密失败 ret=%d", ret);
    return ESP_FAIL;
  }

  int sent = send(udp_socket_, encrypted.data(), encrypted.size(), 0);
  return sent > 0 ? ESP_OK : ESP_FAIL;
}

void MqttProtocol::HandleMqttEvent(esp_event_base_t base, int32_t event_id,
                                   void *event) {
  auto *mqtt_event = static_cast<esp_mqtt_event_t *>(event);
  switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED: {
      {
        std::lock_guard<std::mutex> lock(mutex_);
        connected_ = true;
      }
      ESP_LOGI(TAG, "✅ 小智 MQTT 已连接");
      if (!subscribe_topic_.empty()) {
        esp_mqtt_client_subscribe_single(client_, subscribe_topic_.c_str(), 0);
        ESP_LOGI(TAG, "📥 订阅小智 topic: %s", subscribe_topic_.c_str());
      } else {
        esp_mqtt_client_subscribe_single(client_, publish_topic_.c_str(), 0);
        ESP_LOGI(TAG, "📥 未发现 subscribe_topic，临时订阅 publish_topic");
      }
      if (connected_cb_) {
        connected_cb_();
      }
      xEventGroupSetBits(events_, kMqttConnectedBit);
      break;
    }
    case MQTT_EVENT_DISCONNECTED:
      ESP_LOGW(TAG, "⚠️ 小智 MQTT 已断开");
      {
        std::lock_guard<std::mutex> lock(mutex_);
        connected_ = false;
      }
      if (disconnected_cb_) {
        disconnected_cb_();
      }
      break;
    case MQTT_EVENT_DATA:
      HandleMqttData(mqtt_event);
      break;
    case MQTT_EVENT_ERROR:
      ESP_LOGW(TAG, "⚠️ 小智 MQTT 事件错误");
      xEventGroupSetBits(events_, kMqttFailedBit);
      SetError("小智 MQTT 连接错误。");
      break;
    default:
      (void)base;
      break;
  }
}

void MqttProtocol::HandleMqttData(const esp_mqtt_event_t *event) {
  if (!event || !event->data || event->data_len <= 0) {
    return;
  }

  std::string topic(event->topic ? event->topic : "", event->topic_len);
  std::string chunk(event->data, event->data_len);
  std::string payload;
  if (event->current_data_offset == 0) {
    partial_topic_ = topic;
    partial_payload_.clear();
  }
  partial_payload_.append(chunk);
  if ((int)partial_payload_.size() < event->total_data_len) {
    return;
  }
  payload.swap(partial_payload_);
  partial_topic_.clear();
  HandleJsonPayload(payload);
}

void MqttProtocol::HandleJsonPayload(const std::string &payload) {
  cJSON *root = cJSON_Parse(payload.c_str());
  if (!root) {
    ESP_LOGW(TAG, "⚠️ 小智 MQTT JSON 解析失败 len=%u",
             (unsigned)payload.size());
    return;
  }

  cJSON *type = cJSON_GetObjectItem(root, "type");
  if (cJSON_IsString(type) && std::strcmp(type->valuestring, "hello") == 0) {
    (void)ParseServerHello(root);
  } else if (cJSON_IsString(type) &&
             std::strcmp(type->valuestring, "goodbye") == 0) {
    cJSON *session = cJSON_GetObjectItem(root, "session_id");
    std::string current_session;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      current_session = session_id_;
    }
    const bool session_matches =
        !cJSON_IsString(session) || current_session == session->valuestring;
    ESP_LOGI(TAG, "👋 收到小智 goodbye session=%s current=%s match=%d",
             cJSON_IsString(session) ? session->valuestring : "(无)",
             current_session.empty() ? "(空)" : current_session.c_str(),
             session_matches ? 1 : 0);
    if (session_matches) {
      CloseAudioChannel(false, AudioChannelCloseReason::kServerGoodbye);
    } else {
      ESP_LOGW(TAG, "⚠️ 忽略旧会话小智 goodbye");
    }
  } else if (incoming_json_cb_) {
    incoming_json_cb_(root);
  }

  cJSON_Delete(root);
}

esp_err_t MqttProtocol::ParseServerHello(const cJSON *root) {
  cJSON *transport = cJSON_GetObjectItem(root, "transport");
  if (!cJSON_IsString(transport) || std::strcmp(transport->valuestring, "udp") != 0) {
    ESP_LOGE(TAG, "❌ 小智 hello transport 不支持");
    return ESP_ERR_NOT_SUPPORTED;
  }

  cJSON *session = cJSON_GetObjectItem(root, "session_id");
  cJSON *audio = cJSON_GetObjectItem(root, "audio_params");
  cJSON *udp = cJSON_GetObjectItem(root, "udp");
  if (!cJSON_IsString(session) || !cJSON_IsObject(udp)) {
    ESP_LOGE(TAG, "❌ 小智 hello 缺少 session 或 UDP 配置");
    return ESP_ERR_INVALID_RESPONSE;
  }

  cJSON *server = cJSON_GetObjectItem(udp, "server");
  cJSON *port = cJSON_GetObjectItem(udp, "port");
  cJSON *key = cJSON_GetObjectItem(udp, "key");
  cJSON *nonce = cJSON_GetObjectItem(udp, "nonce");
  if (!cJSON_IsString(server) || !cJSON_IsNumber(port) ||
      !cJSON_IsString(key) || !cJSON_IsString(nonce)) {
    ESP_LOGE(TAG, "❌ 小智 UDP 加密参数不完整");
    return ESP_ERR_INVALID_RESPONSE;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  session_id_ = session->valuestring;
  udp_server_ = server->valuestring;
  udp_port_ = (uint16_t)port->valueint;
  aes_nonce_ = DecodeHexString(nonce->valuestring);
  const std::string aes_key = DecodeHexString(key->valuestring);
  if (aes_key.size() != 16 || aes_nonce_.size() != 16) {
    ESP_LOGE(TAG, "❌ 小智 AES 参数长度异常 key=%u nonce=%u",
             (unsigned)aes_key.size(), (unsigned)aes_nonce_.size());
    return ESP_ERR_INVALID_SIZE;
  }

  if (audio) {
    cJSON *sample_rate = cJSON_GetObjectItem(audio, "sample_rate");
    cJSON *frame_duration = cJSON_GetObjectItem(audio, "frame_duration");
    if (cJSON_IsNumber(sample_rate)) {
      server_sample_rate_ = sample_rate->valueint;
    }
    if (cJSON_IsNumber(frame_duration)) {
      server_frame_duration_ = frame_duration->valueint;
    }
  }

  if (aes_ready_) {
    mbedtls_aes_free(&aes_ctx_);
    mbedtls_aes_init(&aes_ctx_);
  }
  int ret = mbedtls_aes_setkey_enc(
      &aes_ctx_, reinterpret_cast<const unsigned char *>(aes_key.data()), 128);
  if (ret != 0) {
    ESP_LOGE(TAG, "❌ 小智 AES key 设置失败 ret=%d", ret);
    return ESP_FAIL;
  }
  aes_ready_ = true;
  local_sequence_ = 0;
  remote_sequence_ = 0;
  ESP_LOGI(TAG, "✅ 小智 server hello: session=%s udp=%s:%u sr=%d dur=%d",
           session_id_.c_str(), udp_server_.c_str(), udp_port_,
           server_sample_rate_, server_frame_duration_);
  xEventGroupSetBits(events_, kServerHelloBit);
  return ESP_OK;
}

esp_err_t MqttProtocol::ConnectUdpSocket() {
  std::lock_guard<std::mutex> lock(mutex_);
  CloseUdpSocketLocked();

  struct addrinfo hints = {};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_DGRAM;
  struct addrinfo *res = nullptr;
  char port_text[8] = {};
  snprintf(port_text, sizeof(port_text), "%u", udp_port_);
  int err = getaddrinfo(udp_server_.c_str(), port_text, &hints, &res);
  if (err != 0 || !res) {
    ESP_LOGE(TAG, "❌ 解析小智 UDP 地址失败: %s", udp_server_.c_str());
    return ESP_FAIL;
  }

  udp_socket_ = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (udp_socket_ < 0) {
    freeaddrinfo(res);
    ESP_LOGE(TAG, "❌ 创建小智 UDP socket 失败");
    return ESP_FAIL;
  }
  if (connect(udp_socket_, res->ai_addr, res->ai_addrlen) != 0) {
    freeaddrinfo(res);
    CloseUdpSocketLocked();
    ESP_LOGE(TAG, "❌ 连接小智 UDP socket 失败");
    return ESP_FAIL;
  }
  freeaddrinfo(res);

  udp_rx_running_ = true;
  BaseType_t ok =
      xTaskCreateWithCaps(UdpRxTaskEntry, "xz_udp_rx", 6144, this, 5,
                          &udp_rx_task_, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (ok != pdPASS) {
    udp_rx_running_ = false;
    CloseUdpSocketLocked();
    ESP_LOGE(TAG, "❌ 小智 UDP 接收任务创建失败");
    return ESP_ERR_NO_MEM;
  }
  app_page_runtime_track_task(APP_PAGE_AI_CHAT, "xz_udp_rx", udp_rx_task_);
  ESP_LOGI(TAG, "✅ 小智 UDP 音频通道已打开");
  return ESP_OK;
}

void MqttProtocol::UdpRxTaskEntry(void *arg) {
  auto *self = static_cast<MqttProtocol *>(arg);
  self->UdpRxTask();
  app_page_runtime_untrack_current_task();
  vTaskDeleteWithCaps(nullptr);
}

void MqttProtocol::UdpRxTask() {
  std::vector<uint8_t> buffer(kUdpRxBufferSize);
  while (udp_rx_running_) {
    int len = -1;
    int socket_copy = -1;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      socket_copy = udp_socket_;
    }
    if (socket_copy >= 0) {
      len = recv(socket_copy, buffer.data(), buffer.size(), 0);
    }
    if (!udp_rx_running_) {
      break;
    }
    if (len <= 16) {
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }
    if (buffer[0] != 0x01) {
      ESP_LOGW(TAG, "⚠️ 忽略未知小智 UDP 包 type=0x%02x", buffer[0]);
      continue;
    }

    std::unique_ptr<AudioPacket> packet(new AudioPacket());
    packet->sample_rate = server_sample_rate_;
    packet->frame_duration = server_frame_duration_;
    packet->timestamp = ntohl(*(uint32_t *)&buffer[8]);
    uint32_t sequence = ntohl(*(uint32_t *)&buffer[12]);
    if (sequence < remote_sequence_) {
      ESP_LOGW(TAG, "⚠️ 忽略过期小智音频包 seq=%u", (unsigned)sequence);
      continue;
    }
    if (sequence != remote_sequence_ + 1) {
      ESP_LOGW(TAG, "⚠️ 小智音频包序号跳变 got=%u expect=%u",
               (unsigned)sequence, (unsigned)(remote_sequence_ + 1));
    }

    size_t payload_size = (size_t)len - aes_nonce_.size();
    packet->payload.resize(payload_size);
    size_t nc_off = 0;
    uint8_t stream_block[16] = {0};
    int ret = mbedtls_aes_crypt_ctr(&aes_ctx_, payload_size, &nc_off,
                                    buffer.data(), stream_block,
                                    buffer.data() + aes_nonce_.size(),
                                    packet->payload.data());
    if (ret != 0) {
      ESP_LOGE(TAG, "❌ 小智音频包解密失败 ret=%d", ret);
      continue;
    }
    remote_sequence_ = sequence;
    if (incoming_audio_cb_) {
      incoming_audio_cb_(std::move(packet));
    }
  }

  ESP_LOGI(TAG, "🧹 小智 UDP 接收任务退出");
  {
    std::lock_guard<std::mutex> lock(mutex_);
    udp_rx_task_ = nullptr;
  }
}

void MqttProtocol::CloseUdpSocketLocked() {
  udp_rx_running_ = false;
  if (udp_socket_ >= 0) {
    shutdown(udp_socket_, SHUT_RDWR);
    closesocket(udp_socket_);
    udp_socket_ = -1;
  }
}

void MqttProtocol::WaitUdpTaskExit() {
  for (int waited = 0; waited < 2000; waited += 20) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!udp_rx_task_) {
        return;
      }
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  ESP_LOGW(TAG, "⚠️ 小智 UDP 接收任务退出等待超时");
}

void MqttProtocol::SetError(const std::string &message) {
  ESP_LOGW(TAG, "⚠️ %s", message.c_str());
  if (error_cb_) {
    error_cb_(message);
  }
}

void MqttProtocol::OnIncomingJson(JsonCallback callback) {
  incoming_json_cb_ = std::move(callback);
}

void MqttProtocol::OnIncomingAudio(AudioCallback callback) {
  incoming_audio_cb_ = std::move(callback);
}

void MqttProtocol::OnConnected(StateCallback callback) {
  connected_cb_ = std::move(callback);
}

void MqttProtocol::OnDisconnected(StateCallback callback) {
  disconnected_cb_ = std::move(callback);
}

void MqttProtocol::OnAudioChannelOpened(StateCallback callback) {
  audio_opened_cb_ = std::move(callback);
}

void MqttProtocol::OnAudioChannelClosed(AudioChannelClosedCallback callback) {
  audio_closed_cb_ = std::move(callback);
}

void MqttProtocol::OnNetworkError(ErrorCallback callback) {
  error_cb_ = std::move(callback);
}

}  // namespace xiaozhi
