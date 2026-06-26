# Slia Audio ES8389

`slia_audio_es8389` 是面向 ESP-IDF 的 ES8389 音频 Codec 组件，当前默认提供 Xiaozhi `AudioCodec` 抽象下的生产驱动适配类 `Es8389AudioCodec`。组件重点解决 ES8389 在全双工播放、采集和设备端 AEC 场景下的初始化、输入输出通道管理、PA 控制以及硬件回采参考通道配置问题。

该组件适合以下场景：

- 使用 ES8389 作为模拟麦克风输入和扬声器输出 Codec。
- 需要在同一条 I2S 链路上同时进行播放和录音。
- 需要为 ESP-SR AFE、WebRTC AEC 或类似算法提供 `[麦克风 | 回放参考]` 双通道输入。
- 项目已有统一音频抽象，希望通过 `AudioCodec` 派生类接入板级驱动。

## 组件能力

- 基于 `esp_codec_dev` 创建 ES8389 输入、输出设备。
- 支持 ES8389 从模式，MCLK 可按硬件设计选择是否使用。
- 支持全双工 I2S，输入和输出采样率保持一致。
- 输出固定按双声道打开，单声道 PCM 会在写入时复制为左右声道。
- 输入可按单声道麦克风或双声道 `[麦克风 | 回放参考]` 工作。
- 播放打开时自动拉高 PA 控制脚，关闭输出时自动拉低。
- 初始化和输入打开后修正 ES8389 硬件 AEC 回采路径，使 DAC2 回放参考进入 ADC2。
- 软件延迟参考通道默认关闭，不占用额外音频缓冲。
- 输入输出 open/close 等控制路径使用互斥锁保护；`Read()` 和 `Write()` 热路径不共用该锁，保证全双工录音和播放可并行运行，避免破坏 AEC 参考时序。

## 依赖

组件依赖 ESP-IDF 5.x 及以下组件：

- `driver`
- `esp_driver_gpio`
- `esp_driver_i2c`
- `esp_driver_i2s`
- `esp_codec_dev`
- `esp_timer`
- `heap`

当前默认构建目标是 `Es8389AudioCodec`，因此还需要项目提供 Xiaozhi 风格的 `audio_codec.h` 基类。如果移植到非 Xiaozhi 工程，可以保留 ES8389 初始化和读写逻辑，将 `AudioCodec` 继承关系替换为目标项目自己的音频抽象。

## 公开接口

### `Es8389AudioCodec`

头文件：

```cpp
#include "slia_audio_es8389/es8389_audio_codec.h"
```

构造函数：

```cpp
Es8389AudioCodec(
    void* i2c_master_handle,
    i2c_port_t i2c_port,
    int input_sample_rate,
    int output_sample_rate,
    gpio_num_t mclk,
    gpio_num_t bclk,
    gpio_num_t ws,
    gpio_num_t dout,
    gpio_num_t din,
    gpio_num_t pa_pin,
    uint8_t es8389_addr,
    bool use_mclk = true,
    bool input_reference = false);
```

参数说明：

| 参数 | 说明 |
| :--- | :--- |
| `i2c_master_handle` | 已创建的 I2C master bus handle，传给 `esp_codec_dev` 控制接口使用。 |
| `i2c_port` | Codec 所在 I2C 控制器端口。 |
| `input_sample_rate` | 输入采样率，单位 Hz。全双工场景下应与输出采样率一致。 |
| `output_sample_rate` | 输出采样率，单位 Hz。 |
| `mclk` | I2S MCLK GPIO；未使用 MCLK 时传 `GPIO_NUM_NC`。 |
| `bclk` | I2S bit clock GPIO。 |
| `ws` | I2S word select / LRCK GPIO。 |
| `dout` | 主控输出到 Codec 的 I2S 数据 GPIO。 |
| `din` | Codec 输出到主控的 I2S 数据 GPIO。 |
| `pa_pin` | 外部功放使能 GPIO；没有外部功放控制时传 `GPIO_NUM_NC`。 |
| `es8389_addr` | ES8389 的 7-bit I2C 地址。 |
| `use_mclk` | 是否让 ES8389 使用外部 MCLK。 |
| `input_reference` | 是否启用双通道输入参考。启用后输入格式为 `[麦克风 | 回放参考]`。 |

继承自 `AudioCodec` 的常用接口：

| 接口 | 说明 |
| :--- | :--- |
| `Start()` | 启动音频 Codec 抽象层，初始化默认音量等运行状态。 |
| `EnableOutput(bool enable)` | 打开或关闭 ES8389 输出设备，并同步控制 PA。 |
| `EnableInput(bool enable)` | 打开或关闭 ES8389 输入设备；启用参考通道时会再次确认硬件回采配置。 |
| `SetOutputVolume(int volume)` | 设置输出音量，取值范围由 `esp_codec_dev` 驱动约束。 |
| `SetInputGain(float gain)` | 设置输入增益，当前默认初始化为 `40.0`。 |
| `OutputData(std::vector<int16_t>& data)` | 写入一帧 PCM。当前输出设备按双声道打开，单声道输入会复制为左右声道。 |
| `InputData(std::vector<int16_t>& data)` | 读取一帧 PCM。启用 `input_reference` 时，数据为双声道交织格式。 |
| `input_enabled()` / `output_enabled()` | 查询输入、输出设备当前状态。 |
| `input_sample_rate()` / `output_sample_rate()` | 查询输入、输出采样率。 |
| `input_channels()` / `output_channels()` | 查询输入、输出声道数。 |

## 典型调用方式

下面示例展示板级代码如何创建 Codec。示例中的 GPIO、I2C 端口和 I2S 端口均来自板级配置宏，组件文档不固定任何具体引脚。

```cpp
#include "slia_audio_es8389/es8389_audio_codec.h"

std::unique_ptr<AudioCodec> CreateAudioCodec(void* codec_i2c_bus)
{
    return std::make_unique<Es8389AudioCodec>(
        codec_i2c_bus,
        AUDIO_CODEC_I2C_PORT,
        AUDIO_INPUT_SAMPLE_RATE,
        AUDIO_OUTPUT_SAMPLE_RATE,
        AUDIO_I2S_MCLK_GPIO,
        AUDIO_I2S_BCLK_GPIO,
        AUDIO_I2S_WS_GPIO,
        AUDIO_I2S_DOUT_GPIO,
        AUDIO_I2S_DIN_GPIO,
        AUDIO_PA_ENABLE_GPIO,
        AUDIO_CODEC_I2C_ADDR,
        AUDIO_CODEC_USE_MCLK,
        true);
}
```

常见启动流程：

```cpp
auto codec = CreateAudioCodec(codec_i2c_bus);

codec->Start();
codec->SetOutputVolume(70);
codec->EnableOutput(true);
codec->EnableInput(true);
```

播放 PCM：

```cpp
std::vector<int16_t> pcm(frame_samples);
// 填充 pcm...
codec->OutputData(pcm);
```

采集 PCM：

```cpp
std::vector<int16_t> pcm(frame_samples * codec->input_channels());

if (codec->InputData(pcm)) {
    // input_reference = true 时：
    // pcm[0] 是麦克风声道，pcm[1] 是回放参考声道，后续样本按双声道交织排列。
}
```

## AEC 回放参考

设备端 AEC 通常需要同时拿到近端麦克风信号和远端播放参考信号。启用 `input_reference` 后，本驱动会把输入声道配置为双通道：

```text
channel 0: 麦克风输入
channel 1: 回放参考
```

ES8389 基础配置中虽然可以打开 DAC 到 ADC 的参考路径，但在部分硬件和驱动组合下，第二路参考声道可能不稳定或没有有效信号。驱动会在两个时机显式修正 ES8389 寄存器：

- Codec 初始化完成后。
- 输入设备每次重新打开后。

修正内容是打开 ES8389 `0x31` 寄存器中的 `DAC2ADC2_MIX_ON` 位，使 DAC2 播放信号稳定回采到 ADC2 输出。这样 AFE 可以按 `MR` 输入格式获取 `[麦克风 | 回放参考]` 数据。

软件延迟参考逻辑保留在源码中，但默认关闭。当前推荐优先使用 ES8389 硬件回采路径，只有在硬件设计无法提供回采参考时，再评估是否启用软件参考。

## 线程与生命周期

`EnableInput()`、`EnableOutput()` 和 `SetOutputVolume()` 使用互斥锁保护底层 `esp_codec_dev` 的 open、close 和控制操作。`Read()` 与 `Write()` 是音频热路径，不持有该互斥锁，保证全双工采集和播放可以并行进行，避免录音流和回放参考被人为串行化。输入、输出使能状态使用原子变量保存，便于音频服务线程安全查询当前设备状态。

建议调用层遵循以下原则：

- 在开始音频任务前完成 Codec 对象创建。
- 在播放前调用 `EnableOutput(true)`。
- 在录音或 AEC 前调用 `EnableInput(true)`。
- 停止音频任务后再关闭输入、输出。
- 避免在 `Read()` / `Write()` 活跃时频繁切换输入输出开关；如确需关闭设备，应先停止对应音频任务或通过上层状态机串行化生命周期。
- 不要在对象析构后继续持有 `input_device()` 或 `output_device()` 句柄。

## 日志策略

默认日志只保留初始化和关键异常。实时音频诊断信息使用 `DEBUG` 级别输出，包括：

- 麦克风峰值。
- 回放参考峰值。
- 输出峰值窗口。
- 输出写入次数。
- `codec_read` / `output_write` 耗时。
- AFE `feed` / `fetch` / `post-fetch` 耗时。

调试 AEC 时，可以临时提高 `Es8389AudioCodec` 和 `AfeAudioProcessor` 的日志级别；发布固件建议保持默认级别，避免串口日志和诊断统计影响音频实时性。

## 可选测试封装

源码中保留了 `SliaAudioEs8389` 测试封装，提供 I2C 扫描、寄存器快照、单声道录音、单声道转双声道播放、PCM 统计和 PSRAM 优先分配等辅助能力。当前组件 CMake 默认不编译该封装，避免测试 API 和生产驱动同时进入固件。需要独立录放测试工具时，可以在组件 CMake 中显式加入 `slia_audio_es8389.cc`。

## 发布前检查

开源发布前建议补充以下内容：

- `LICENSE` 文件。
- 独立示例工程或 `examples/` 目录。
- 目标 ESP-IDF 版本范围。
- 已验证的 ES8389 硬件连接说明，建议放在项目示例或板级 README 中，而不是组件 API 文档中。
