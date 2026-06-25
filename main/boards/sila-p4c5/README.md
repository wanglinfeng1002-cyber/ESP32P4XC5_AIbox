# Sila P4C5 板级说明

## 音频链路

- Codec：ES8389，I2C 控制地址为 7-bit `0x10`，驱动配置使用 Espressif 组件要求的 8-bit 写地址 `0x20`。
- I2S：P4 作为主机输出 BCLK/LRCK，ES8389 工作在从模式。
- MCLK：本板 ES8389 不接外部 MCLK，驱动设置 `use_mclk=false`，由 ES8389 使用 BCLK/LRCK 派生内部时钟。
- 采样率：输入和输出统一使用 `16000 Hz`。ES8389 组件在无 MCLK 模式下会按 BCLK/LRCK 配内部系数，当前已验证 16k 链路稳定。
- 输出：Xiaozhi 解码出的单声道 PCM 在 ES8389 驱动中复制为左右双声道，再送入 DAC。
- AEC：默认启用 Xiaozhi 设备端 AEC，ES8389 输入按 `MR` 两声道送入 AFE，左声道是麦克风，右声道是 DAC 回放参考。
- 回声抑制：设备端 AEC 模式下同时启用 AFE VAD。AEC 输出中被判定为非近端语音的帧会发静音到云端，避免小智播放自己的语音后被 ASR 再次识别成用户输入。
- 调试日志：ES8389 输入日志会同时打印 `mic_peak` 和 `ref_peak`。播放 TTS 时 `ref_peak` 应明显变化；如果 `ref_peak` 长期为 0，说明 DAC 回放参考没有进入 AFE，需优先检查 codec reference 配置和 I2S 双声道输入。
- PA：`PA_CTRL` 由板级驱动直接配置和拉高/拉低，codec 组件内部不再接管 PA GPIO。

启动日志会扫描 codec I2C 总线，并打印 ES8389 是否出现在 7-bit 地址 `0x10`。
