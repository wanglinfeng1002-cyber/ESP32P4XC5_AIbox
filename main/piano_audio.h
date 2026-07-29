// -*- coding: utf-8 -*-
// 钢琴发声：ES8389 codec + I2S 输出 + 内置加法合成器（无采样文件，纯实时合成）。
// 与 UI 解耦，ui_piano 通过 ui_piano_set_note_cb() 把音符事件送进来。
#pragma once

#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// 初始化 I2S + ES8389 + 合成任务。失败不影响 UI，只是没声音。
esp_err_t piano_audio_init(void);

// MIDI 音号（C2=36，中央 C4=60，A4=69=440Hz）。可重复按同一音，会重新触发。
void piano_audio_note_on(int midi_note);
void piano_audio_note_off(int midi_note);

// 主音量 0~100
void piano_audio_set_volume(int percent);

#ifdef __cplusplus
}
#endif
