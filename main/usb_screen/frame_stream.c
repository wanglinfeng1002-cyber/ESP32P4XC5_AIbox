#include "frame_stream.h"
#include <string.h>

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

void frame_stream_reset(frame_stream_t *stream)
{
    stream->header_used = 0;
    stream->remaining = 0;
}

void frame_stream_init(frame_stream_t *stream, uint16_t width, uint16_t height,
                       uint32_t max_payload, frame_stream_callbacks_t callbacks, void *ctx)
{
    memset(stream, 0, sizeof(*stream));
    stream->max_width = width;
    stream->max_height = height;
    stream->max_payload = max_payload;
    stream->callbacks = callbacks;
    stream->ctx = ctx;
}

bool frame_stream_pending(const frame_stream_t *stream)
{
    return stream->header_used != 0 || stream->remaining != 0;
}

void frame_stream_feed(frame_stream_t *stream, const uint8_t *data, size_t length)
{
    while (length != 0) {
        if (stream->remaining != 0) {
            const size_t count = length < stream->remaining ? length : stream->remaining;
            stream->callbacks.data(stream->ctx, data, count);
            stream->remaining -= count;
            data += count;
            length -= count;
            if (stream->remaining == 0) {
                stream->callbacks.end(stream->ctx);
            }
            continue;
        }

        const size_t needed = sizeof(stream->header) - stream->header_used;
        const size_t count = length < needed ? length : needed;
        memcpy(stream->header + stream->header_used, data, count);
        stream->header_used += count;
        data += count;
        length -= count;
        if (stream->header_used != sizeof(stream->header)) {
            continue;
        }

        const uint8_t *h = stream->header;
        // 协议低 10 位为帧号，高 22 位为长度；显式解析避免位域布局依赖。
        const uint32_t packed = (uint32_t)h[12] | ((uint32_t)h[13] << 8) |
                                ((uint32_t)h[14] << 16) | ((uint32_t)h[15] << 24);
        const frame_stream_header_t header = {
            .type = h[2], .width = read_le16(h + 8),
            .height = read_le16(h + 10), .total = packed >> 10,
        };
        const bool end = header.type == 0xff && header.total == 0;
        const bool valid = header.type <= 3 && header.total > 0 &&
            header.total <= stream->max_payload &&
            read_le16(h + 4) == 0 && read_le16(h + 6) == 0 &&
            header.width > 0 && header.width <= stream->max_width &&
            header.height > 0 && header.height <= stream->max_height;
        if (!valid && !end) {
            // 原协议没有魔数：只做受尺寸/长度约束的滑窗重同步，不宣称可校验 CRC。
            memmove(stream->header, stream->header + 1, sizeof(stream->header) - 1);
            stream->header_used = sizeof(stream->header) - 1;
            stream->rejected_headers++;
            continue;
        }
        stream->header_used = 0;
        if (end) {
            continue;
        }
        stream->remaining = header.total;
        stream->callbacks.begin(stream->ctx, &header);
    }
}
