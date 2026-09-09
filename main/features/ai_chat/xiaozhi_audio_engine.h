// -*- coding: utf-8 -*-
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "esp_err.h"
#include "xiaozhi_mqtt_protocol.h"

namespace xiaozhi {

class AudioEngine {
 public:
  AudioEngine();
  ~AudioEngine();

  AudioEngine(const AudioEngine &) = delete;
  AudioEngine &operator=(const AudioEngine &) = delete;

  esp_err_t Start(MqttProtocol *protocol);
  void Stop();
  esp_err_t StartCapture();
  void StopCapture();
  void AbortPlayback();
  esp_err_t StartWakeDetection(std::function<void(const std::string &)> callback);
  void StopWakeDetection();
  void PushIncomingAudio(std::unique_ptr<AudioPacket> packet);
  bool IsStarted() const;
  esp_err_t SetOutputVolume(int volume);

 private:
  class Codec;
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace xiaozhi
