// USB Bulk 是字节流，帧头和负载允许任意拆分或合并。
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint16_t width, height;
    uint32_t total;
    uint8_t type;
} frame_stream_header_t;

typedef struct {
    void (*begin)(void *ctx, const frame_stream_header_t *header);
    void (*data)(void *ctx, const uint8_t *data, size_t length);
    void (*end)(void *ctx);
} frame_stream_callbacks_t;

typedef struct {
    uint8_t header[16];
    size_t header_used;
    uint32_t remaining;
    uint32_t rejected_headers;
    uint16_t max_width, max_height;
    uint32_t max_payload;
    frame_stream_callbacks_t callbacks;
    void *ctx;
} frame_stream_t;

void frame_stream_init(frame_stream_t *stream, uint16_t width, uint16_t height,
                       uint32_t max_payload, frame_stream_callbacks_t callbacks, void *ctx);
void frame_stream_reset(frame_stream_t *stream);
void frame_stream_feed(frame_stream_t *stream, const uint8_t *data, size_t length);
bool frame_stream_pending(const frame_stream_t *stream);
