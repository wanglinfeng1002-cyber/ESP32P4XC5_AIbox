# 音频服务架构

## 6.2 寸 AIbox 唤醒排查

2026-09-10：当前工程为小智 2.4.2，采用统一 AFE 引擎，已不是旧版 `features/ai_chat` 实现。
`wn9_nihaoxiaozhi_tts` 对应“你好小智”。最新触摸打断模式下 ES8389 只采集麦克风一个通道。

此前双通道模式的修正（通用引擎保留，当前板级配置已关闭 AEC）：

- 静默待机及无播放的对话录音不启用 AEC。播放队列、解码或输出仍忙时，唤醒保留 AEC，对话录音按设备 AEC 设置启用。
- 播放结束后保留 300 ms 软件尾音窗口，再停用 AEC；窗口覆盖 I2S 排空与尾音，需结合实机声学效果调校。
- 音频输入任务报告 `IsPlaybackIdle()`，AFE fetch 任务执行控制开关，避免从播放线程直接操作 AFE。
- 不重复启停已经生效的 WakeNet，避免仅因播放状态切换而重置检测状态。
- 修正 `XZ_AUDIO_INPUT_PROBE` 定义晚于使用位置的问题，并用原子变量保护跨任务统计。

`音频探针` 的 `afe峰值/afe帧数` 只统计对话上行，待机时为零是正常的。
待机检测看 `AFE探针` 的 `out峰值`，控制状态看 `音频控制`；识别成功必须看到 `Wake word detected`。
两个探针的统计窗口不完全对齐，不能只凭一对峰值计算衰减或证明参考信号与人声相关。

回归入口为 `tools/tests/afe_playback_policy_test.py`，使用实际控制函数验证待机、播放、尾音、录音及控制失败重试。
触摸模式回归入口为 `tools/tests/touch_interrupt_test.py`，验证回答时清空播报并转入聆听，以及首页、连接和聆听期间的点击边界。
触摸版构建与上述两项回归均通过，COM107 烧录哈希校验通过；启动日志 `.cache/touch-interrupt-boot-0910.log` 确认单麦输入、AEC 参考关闭且 AFE 流程无 AEC。

此前双通道模式验证：固件构建与控制策略回归通过，应用已按当前分区地址 `0x20000` 烧录并通过哈希校验。
`.cache/wake-policy-boot-0910.log` 显示待机 `唤醒=1 AEC=0`，启动提示音期间 `AEC=1`，尾音结束后回到 `AEC=0`。
待机麦克风与 AFE 输出峰值已可对应（例如均为 570）；180 秒日志未见崩溃，但两次电脑合成口令测试没有检测事件。
这次电脑扬声器测试的声学条件未经确认；实际唤醒以之后的现场日志为准。

后续触摸打断版日志 `.cache/reminder-boot-0910.log` 在 109.750 秒捕获 `Wake word detected: 你好小智`，随后进入正常对话。
`.cache/reminder-audio-boot-0910.log` 又在 49.553 秒、89.137 秒捕获现场唤醒。默认关闭 `CONFIG_XZ_AUDIO_DIAGNOSTICS`，输入和 AFE 热路径不再做周期峰值、帧数统计；排查时可通过 menuconfig 重新启用。音频控制状态降为调试日志，识别成功事件、错误及提醒音频统计继续保留。
主动提醒曾只有文本、没有声音：本项目 MQTT 文字和 UDP 音频分离，提醒没有麦克风上行，UDP 回传路径未建立。
提醒启动现在先发送由全零 PCM 编码的 3 帧 Opus，再发 detect；新增原子播放计数区分收包、成功解码、输出和非零 PCM。

`AudioService` owns one input engine and keeps codec I/O, Opus encoding/decoding,
and network queues independent from the chip-specific speech pipeline.

## Input engines

The old `AudioProcessor + WakeWord` combinations have been replaced by a single
`AudioEngine` interface. `AudioInputTask` reads PCM once and feeds exactly one
engine.

| Target | Engine | Wake word | Uplink processing |
| --- | --- | --- | --- |
| ESP32-S3 / ESP32-P4 / ESP32-S31 | `AfeAudioEngine` | WakeNet inside AFE, or MultiNet fed from AFE output | FD AEC + VAD when audio processing is enabled |
| ESP32 / ESP32-C3 / ESP32-C5 / ESP32-C6 | `LiteAudioEngine` | Standalone WakeNet when configured | Raw mono PCM |

`AfeAudioEngine` owns a single FD AFE instance. WakeNet and voice uplink share
that instance, so enabling both no longer creates two AFE pipelines. For custom
MultiNet wake words, AFE fetch output is passed to `CustomWakeWord`; MultiNet is
not created on the smaller targets.

6.2 寸板当前启用 `CONFIG_TOUCH_ONLY_INTERRUPTION`，设备端和服务端 AEC 均关闭。
ES8389 只向 AFE 提供单声道麦克风，不建立回放参考通道，AFE 不初始化 AEC。
待机检测“你好小智”；回答期间关闭录音上传和唤醒检测，触摸打断清空播放队列后进入自动停止聆听。
通用引擎为其他模式保留 `AEC_MODE_VOIP_HIGH_PERF` 与 `AEC_NLP_LEVEL_NORMAL` 配置。
未启用 WebRTC/NSNet 降噪。

When wake-word audio upload is enabled, the most recent two seconds of PCM are
stored in a single 64 KB PSRAM ring buffer. WakeNet and MultiNet share the same
cache implementation, and the encoder reads it one Opus frame at a time. This
avoids the previous per-chunk internal-SRAM allocations and temporary PCM
concatenation buffer.

## Input data flow

```mermaid
flowchart LR
    Mic[Microphone] --> Codec[AudioCodec]
    Codec --> Input[AudioInputTask]
    Input --> Engine[One AudioEngine]
    Engine --> Wake[Wake-word event]
    Engine --> PCM[16 kHz mono PCM]
    PCM --> EncodeQueue[audio_encode_queue_]
    EncodeQueue --> Opus[OpusCodecTask]
    Opus --> SendQueue[audio_send_queue_]
    SendQueue --> App[Application / network]
```

Wake-word detection and voice processing are independent runtime states on the
same engine. On boards with a playback reference, AEC follows actual playback activity and the short playback tail;
it is disabled during silent standby and enabled during playback for wake-word
detection or when voice processing requests device AEC.

## Output data flow

```mermaid
flowchart LR
    App[Application / network] --> DecodeQueue[audio_decode_queue_]
    DecodeQueue --> Opus[OpusCodecTask]
    Opus --> PlaybackQueue[audio_playback_queue_]
    PlaybackQueue --> Output[AudioOutputTask]
    Output --> Codec[AudioCodec]
    Codec --> Speaker[Speaker]
```

## Tasks and power management

- `AudioInputTask` reads codec input and feeds the selected engine.
- `AudioOutputTask` drains decoded PCM to the codec output.
- `OpusCodecTask` encodes uplink PCM and decodes downlink packets.
- `AfeAudioEngine` has its own AFE fetch task on S3/P4/S31.

The audio power timer still enables and disables codec ADC/DAC channels based on
activity; the engine refactor does not change that policy.
