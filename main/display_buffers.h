#pragma once
#include <stdbool.h>
#include <stdint.h>

// 第三个缓冲允许 PPA 与旧帧退出扫描并行，避免双缓冲保守同步把 60Hz 面板限到约 30FPS。
#define USB_SCREEN_FRAMEBUFFERS 3
#ifdef CONFIG_APP_USB_SCREEN_MODE
#define PANEL_FRAMEBUFFERS USB_SCREEN_FRAMEBUFFERS
#else
#define PANEL_FRAMEBUFFERS 2
#endif

typedef struct {
    bool retiring[USB_SCREEN_FRAMEBUFFERS];
    uint32_t retired_at[USB_SCREEN_FRAMEBUFFERS];
    uint8_t submitted;
} framebuffer_sync_t;

static inline bool framebuffer_sync_ready(const framebuffer_sync_t *state, uint8_t index, uint32_t refresh)
{
    return index != state->submitted && (!state->retiring[index] ||
        (uint32_t)(refresh - state->retired_at[index]) >= 2);
}

static inline void framebuffer_sync_submit(framebuffer_sync_t *state, uint8_t index, uint32_t refresh)
{
    state->retiring[state->submitted] = true;
    state->retired_at[state->submitted] = refresh;
    state->submitted = index;
    state->retiring[index] = false;
}
