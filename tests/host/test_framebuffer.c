#include "display_buffers.h"

int run_framebuffer_tests(void)
{
    // 模拟 DMA 先读取待扫描地址、稍后完成回调；期间允许任务提交新地址。
    // 验证所有获准写入的 framebuffer 都不属于正在扫描或已被 DMA 锁定的缓冲。
    for (uint32_t seed = 1; seed <= 100; ++seed) {
        framebuffer_sync_t state = {0};
        uint32_t random = seed, refresh = UINT32_MAX - 10;
        uint8_t requested = 0, scanning = 0, latched = 0, next = 1;
        bool dma_pending = false;
        for (unsigned step = 0; step < 10000; ++step) {
            random = random * 1664525U + 1013904223U;
            if ((random >> 16) % 3 == 0) {
                if (framebuffer_sync_ready(&state, next, refresh)) {
                    if (next == scanning || (dma_pending && next == latched)) return __LINE__;
                    requested = next;
                    framebuffer_sync_submit(&state, next, refresh);
                    next = (next + 1) % USB_SCREEN_FRAMEBUFFERS;
                }
            } else if (!dma_pending) {
                latched = requested;
                dma_pending = true;
            } else {
                scanning = latched;
                refresh++;
                dma_pending = false;
            }
        }
    }
    return 0;
}
