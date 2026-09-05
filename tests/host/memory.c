#include "string.h"
int memcmp(const void *a, const void *b, size_t count)
{
    const unsigned char *left = a, *right = b;
    for (size_t i = 0; i < count; ++i) if (left[i] != right[i]) return left[i] - right[i];
    return 0;
}
// 主机测试使用无运行库 DLL，避免依赖 Visual Studio 安装。
void *memcpy(void *dst, const void *src, size_t count)
{
    unsigned char *d = dst;
    const unsigned char *s = src;
    for (size_t i = 0; i < count; ++i) d[i] = s[i];
    return dst;
}
void *memmove(void *dst, const void *src, size_t count)
{
    unsigned char *d = dst;
    const unsigned char *s = src;
    if (d < s) return memcpy(dst, src, count);
    for (size_t i = count; i > 0; --i) d[i - 1] = s[i - 1];
    return dst;
}
void *memset(void *dst, int value, size_t count)
{
    unsigned char *d = dst;
    for (size_t i = 0; i < count; ++i) d[i] = (unsigned char)value;
    return dst;
}
