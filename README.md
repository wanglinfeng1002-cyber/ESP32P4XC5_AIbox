**简体中文** | [English](README_EN.md)

# ESP32-P4X + ESP32-C5 AIbox · 小智圆屏（`xiaozhi-p4c5`）

本分支基于 `xiaozhi-esp32`（`2.2.6`）移植到 **ESP32-P4X（v3.x）+ ESP32-C5** AIbox 主板，通过 ESP-Hosted 1-bit SDIO 提供 Wi-Fi，支持语音对话、设备端 AEC、AXP2101 电源管理与 SD 卡 MJPEG 表情动画。

## 支持板型

| 板型 | 屏幕与触摸 | 主要特性 | 详细说明 |
| --- | --- | --- | --- |
| **`sila-p4c5-2.8in`**（默认） | 2.8 英寸 ST7701 圆屏（`480×480`，RGB565）+ CST826 触摸 | 语音对话、BOOT 键配网/切换对话、SD 卡五类 MJPEG 表情视频 | [2.8 寸板级说明](main/boards/sila-p4c5-2.8in/README.md) |
| **`sila-p4c5`** | 4 英寸 ST7703 方屏（`720×720`）+ GT911 触摸 | ES8389 音频（16 kHz 无 MCLK 全双工 + AEC）、AXP2101、SD 卡 | [4 寸板级说明](main/boards/sila-p4c5/README.md) |

## 硬件与环境要点

- **目标芯片与 SDK**：ESP32-P4 v3.x（P4X），使用 **ESP-IDF v5.5.5**（v3.x 与 v1.x 固件互不兼容）。
- **网络**：ESP32-C5 通过 1-bit SDIO 接入 ESP-Hosted（P4 经 SDIO 给空白 C5 首刷固件的流程见 `main` 分支）。
- **音频与电源**：ES8389 Codec（I2C0 + I2S，16 kHz，PA 使能 GPIO31）与 AXP2101 PMU（I2C1 地址 `0x34`，`AXP_IRQ=GPIO6`）。
- **SD 卡表情视频（2.8 寸圆屏）**：在 `/sdcard/mjpeg/` 下放置 `480×480`、`24fps` 的 `standby.mjpeg`、`dialogue.mjpeg`、`happy.mjpeg`、`angry.mjpeg`、`surprised.mjpeg`，初始化时加载到 PSRAM 播放。

## 构建

在已激活 ESP-IDF v5.5.5 的环境中运行：

```sh
# 默认 2.8 寸圆屏板型
python scripts/release.py sila-p4c5-2.8in

# 4 寸方屏板型
python scripts/release.py sila-p4c5
```

> 硬件引脚定义、DSI 时序、AXP2101 电源树与实机验收注意事项请分别查阅 [2.8 寸板级说明](main/boards/sila-p4c5-2.8in/README.md) 和 [4 寸板级说明](main/boards/sila-p4c5/README.md)。
