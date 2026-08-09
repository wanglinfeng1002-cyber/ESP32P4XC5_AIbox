/* SPDX-License-Identifier: MIT */

#include "codex_ogg_demuxer.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

#include "esp_log.h"

static const char *TAG = "codex_ogg";

void CodexOggDemuxer::OnPacket(PacketCallback callback) {
  callback_ = std::move(callback);
}

bool CodexOggDemuxer::Process(const uint8_t *data, size_t len) {
  if (!data || len < 27) return false;

  bool head_seen = false;
  bool tags_seen = false;
  int sample_rate = 16000;
  std::vector<uint8_t> packet;
  packet.reserve(4096);

  size_t pos = 0;
  while (pos + 27 <= len) {
    const uint8_t *page = data + pos;
    if (std::memcmp(page, "OggS", 4) != 0) {
      const uint8_t *next =
          static_cast<const uint8_t *>(std::memchr(page + 1, 'O', len - pos - 1));
      if (!next) break;
      pos = static_cast<size_t>(next - data);
      continue;
    }
    if (page[4] != 0) {
      ESP_LOGW(TAG, "⚠️ 忽略不支持的 Ogg 版本: %u", (unsigned)page[4]);
      return false;
    }

    const size_t seg_count = page[26];
    const size_t seg_table = pos + 27;
    if (seg_table + seg_count > len) return false;

    size_t body_size = 0;
    for (size_t i = 0; i < seg_count; ++i) {
      body_size += data[seg_table + i];
    }
    const size_t body = seg_table + seg_count;
    if (body + body_size > len) return false;

    size_t body_pos = body;
    for (size_t i = 0; i < seg_count; ++i) {
      const uint8_t seg_len = data[seg_table + i];
      if (packet.size() + seg_len > 8192) {
        ESP_LOGW(TAG, "⚠️ Ogg 包过大, 已丢弃");
        packet.clear();
        return false;
      }

      packet.insert(packet.end(), data + body_pos, data + body_pos + seg_len);
      body_pos += seg_len;

      if (seg_len == 255) continue;

      if (!head_seen && packet.size() >= 19 &&
          std::memcmp(packet.data(), "OpusHead", 8) == 0) {
        head_seen = true;
        sample_rate = (int)packet[12] | ((int)packet[13] << 8) |
                      ((int)packet[14] << 16) | ((int)packet[15] << 24);
        if (sample_rate <= 0) sample_rate = 16000;
      } else if (!tags_seen && packet.size() >= 8 &&
                 std::memcmp(packet.data(), "OpusTags", 8) == 0) {
        tags_seen = true;
      } else if (head_seen && tags_seen && callback_ && !packet.empty()) {
        callback_(packet.data(), packet.size(), sample_rate);
      }
      packet.clear();
    }

    pos = body + body_size;
  }

  return head_seen && tags_seen;
}
