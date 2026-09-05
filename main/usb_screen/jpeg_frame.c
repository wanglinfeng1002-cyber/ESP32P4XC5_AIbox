#include "jpeg_frame.h"

static uint16_t be16(const uint8_t *p)
{
    return ((uint16_t)p[0] << 8) | p[1];
}

bool jpeg_frame_info(const uint8_t *data, size_t length, jpeg_frame_info_t *info)
{
    if (!data || !info || length < 4 || data[0] != 0xff || data[1] != 0xd8) return false;
    bool found = false;
    size_t offset = 2;
    while (offset < length) {
        if (data[offset++] != 0xff) return false;
        while (offset < length && data[offset] == 0xff) offset++;
        if (offset == length) return false;
        const uint8_t marker = data[offset++];
        if (marker == 0 || marker == 0xd8 || marker == 0xd9 ||
            (marker >= 0xd0 && marker <= 0xd7)) return false;
        if (length - offset < 2) return false;
        const uint16_t size = be16(data + offset);
        if (size < 2 || size > length - offset) return false;
        const uint8_t *p = data + offset;
        if (marker == 0xc0) {
            if (found || size != 17 || p[2] != 8 || p[7] != 3) return false;
            const uint8_t sampling = p[9];
            if ((sampling != 0x11 && sampling != 0x21 && sampling != 0x22) ||
                p[12] != 0x11 || p[15] != 0x11) return false;
            info->height = be16(p + 3);
            info->width = be16(p + 5);
            if (!info->width || !info->height ||
                ((uint32_t)info->width * info->height) % 8 != 0) return false;
            const uint32_t mx = (sampling >> 4) * 8U, my = (sampling & 15) * 8U;
            info->stride = (info->width + mx - 1) / mx * mx;
            info->rows = (info->height + my - 1) / my * my;
            found = true;
        } else if ((marker >= 0xc1 && marker <= 0xcf) &&
                    marker != 0xc4 && marker != 0xc8 && marker != 0xcc) {
            return false;
        } else if (marker == 0xda) {
            // IDD 输出单扫描基线 JPEG；量化表和熵编码由硬件驱动继续检查。
            return found && size == 12 && p[2] == 3 &&
                p[9] == 0 && p[10] == 63 && p[11] == 0 &&
                length > offset + size + 1 &&
                data[length - 2] == 0xff && data[length - 1] == 0xd9;
        }
        offset += size;
    }
    return false;
}
