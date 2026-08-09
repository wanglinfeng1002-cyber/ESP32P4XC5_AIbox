/* SPDX-License-Identifier: MIT
 * 轻量 Ogg/Opus 解包器: 只处理内置短提示音资源.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

class CodexOggDemuxer {
 public:
  using PacketCallback =
      std::function<void(const uint8_t *data, size_t len, int sample_rate)>;

  void OnPacket(PacketCallback callback);
  bool Process(const uint8_t *data, size_t len);

 private:
  PacketCallback callback_;
};
