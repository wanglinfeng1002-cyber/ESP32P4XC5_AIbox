// -*- coding: utf-8 -*-
// 条形屏桌面钢琴 UI（为 GX610 12 寸 1920x140 横屏设计，无音效）。
// 只依赖 LVGL，不含任何面板/触摸相关代码，换屏后按逻辑分辨率自适应铺满。
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

// 音符事件回调：midi_note 为 MIDI 音号（C2=36，中央 C4=60），on=true 为按下。
// 在 LVGL 任务上下文调用，实现里不得阻塞（发声侧只往队列丢消息）。
typedef void (*ui_piano_note_cb_t)(int midi_note, bool on);

// 注册发声回调；传 NULL 关闭。可在 ui_piano_create() 前后任意时刻调用。
void ui_piano_set_note_cb(ui_piano_note_cb_t cb);

// 在 parent（传 NULL 则用当前活动屏）上铺满一整套钢琴键盘。
// 必须在 lvgl_port 锁内调用。
void ui_piano_create(lv_obj_t *parent);

// ====== 多点直连模式（和弦/多指刮奏）======
// LVGL pointer indev 是单指针模型；面板支持原始多点上报时，改用下面两个接口：
// 键盘脱离 LVGL indev，发声与键面视觉全部由触点集合驱动。

typedef struct {
    int16_t x;    // LVGL 逻辑坐标（调用方已按显示旋转变换）
    int16_t y;
    uint8_t id;   // 触点 ID，用于跨帧跟踪同一根手指
} ui_piano_touch_t;

// 切换为直连模式：按键取消 CLICKABLE（LVGL indev 不再参与），并启动视觉同步定时器。
// 必须在 lvgl_port 锁内、ui_piano_create() 之后调用。
void ui_piano_enable_direct_touch(void);

// 提交一帧完整触点集合（count=0 表示全部抬起）。可从任意任务调用，不需要 LVGL 锁：
// 发声立即触发（回调只做队列投递），键面视觉由内部 lv_timer 在 LVGL 任务里同步。
void ui_piano_touch_update(const ui_piano_touch_t *points, int count);

#ifdef __cplusplus
}
#endif
