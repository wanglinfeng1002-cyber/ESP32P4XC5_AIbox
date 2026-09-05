#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint16_t width, height;
    uint32_t stride, rows;
} jpeg_frame_info_t;

// 校验基线 JPEG 段边界，计算 IDF 5.5.4 按采样 MCU 对齐的输出跨度。
bool jpeg_frame_info(const uint8_t *data, size_t length, jpeg_frame_info_t *info);
