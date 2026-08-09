# Sila P4+C5 Codex Pet USB 终端

本分支把参考工程 `E:\ESP32P4\esp32p4_6.2in_axs15260d` 的 Codex Pet USB 应用移植到 Sila P4+C5 AIbox。参考基线为 `codex-pet-usb` 分支提交 `e576444`；显示、触摸、电源和音频按当前 AIbox 硬件重新适配，没有直接沿用参考板 GPIO。

## 当前功能

- AXS15260D 6.2 寸 MIPI-DSI 显示，物理分辨率 452×1280，应用横屏 1280×452。
- LVGL 9.5 Codex Pet 界面，内置 8 套宠物形象、消息中心和 Token 配额显示。
- USB CDC 事件链路，上位机自动跟踪 Codex 会话并把状态和正式回复推送到屏幕。
- AXS15260D 触摸使用 GPIO27 INT 唤醒独立任务，LVGL 回调只读取缓存；触摸与 AXP2101 复用 I2C1。
- ES8389 提示音输出，单声道 Opus 解码后复制到左右两个输出通道。
- Windows 和 macOS 上位机源码、安装脚本及自检工具位于 `tools/`。

## 移植边界

参考工程和 AIbox 的板级差异如下：

| 功能 | 参考工程 | 当前 AIbox |
| :--- | :--- | :--- |
| LCD 复位 | GPIO24 | GPIO26 |
| LCD 背光 | GPIO29 | GPIO30 |
| 触摸总线 | I2C0，GPIO26/27 | I2C1，GPIO28/29 |
| 触摸中断 | GPIO25 | GPIO27 |
| 触摸复位 | GPIO28 | 与 LCD 复位共线，驱动按未连接处理 |
| 电源管理 | 无 AXP2101 前置初始化 | AXP2101：ALDO2=1.8V、ALDO3=1.5V、ALDO4=3.3V |
| 音频 Codec | ES8311 | ES8389，无 MCLK，PA_CTRL=GPIO31 |
| 方向按键 | GPIO47 | 未引出，固定横屏 |

## 显示与触摸链路

显示沿用已知可用 AXS15260D 组合：LVGL 内部色深 16 位，面板和显示层使用 RGB888；显示缓冲位于 PSRAM，双缓冲、软件旋转，`avoid_tearing=false`。应用在创建界面前设置 `LV_DISPLAY_ROTATION_90`。

触摸链路为：

```text
GPIO27 INT
    -> codex_touch 独立任务读取 AXS15260D
    -> 严格验帧与 I2C 恢复
    -> 更新最近坐标和按压状态
    -> LVGL 事件模式读取缓存
```

全 `FF` 空闲帧和“没有新事件”不会伪造松开动作；持续非法帧由现有触摸驱动执行 I2C 总线恢复。

## 主要目录

| 路径 | 作用 |
| :--- | :--- |
| `main/main.c` | AXP2101、LCD、LVGL、触摸和 Codex Pet 启动顺序 |
| `main/axs15260_lcd.c` | AIbox AXS15260D 板级显示实现 |
| `main/codex_link.c` | USB CDC JSON 事件接收与界面更新 |
| `main/codex_sound.cpp` | ES8389 提示音解码与双通道输出 |
| `components/codex_pet/` | 宠物、消息流、气泡、字体和内置图像资源 |
| `components/esp_lcd_axs15260/` | AXS15260D LCD 与稳定触摸底层驱动 |
| `main/boards/sila-p4c5/` | AXP2101 和 AIbox 板级引脚配置 |
| `tools/` | Codex 会话跟踪、图形上位机、安装和自检工具 |

## 构建

```powershell
cd E:\ESP32P4\ESP32P4C5_AIbox
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
$env:IDF_TOOLS_PATH = 'C:\Espressif'
$env:IDF_PYTHON_ENV_PATH = 'C:\Espressif\python_env\idf5.5_py3.11_env'
cmd /c '"C:\Espressif\frameworks\esp-idf-v5.5.4\export.bat" && idf.py build'
```

构建成功以输出包含 `Project build complete` 为准。构建成功只能证明固件可编译；烧录后仍需通过串口日志和实机确认供电、方向、颜色、触摸及左右声道。

## 上位机

Windows 一键入口：

```powershell
tools\run_host_windows.cmd
```

Windows 调试入口：

```powershell
tools\run_host_debug_windows.cmd
```

macOS 入口：

```bash
chmod +x tools/install_mac.sh tools/run_host_mac.command
./tools/run_host_mac.command
```

命令行会话跟踪：

```powershell
python tools\codex_tail.py
```

上位机默认查找 `VID:PID=303A:4001` 的 USB CDC 设备。生成的 `dist/CodexPetHost.exe` 和 `dist/CodexPetHost` 不纳入源码分支，可分别通过 `tools/build_exe.ps1 -Clean` 和 `tools/build_exe.sh --clean` 重建。

## 验证状态

- 源码与板级适配：已移植。
- ESP-IDF 5.5.4 构建：已通过，输出包含 `Project build complete`。
- 固件大小：`0x6820a0` 字节，8 MiB factory 分区剩余 19%。
- 实机显示、触摸和 ES8389 双喇叭：需要烧录后确认，不能仅凭构建成功判定。
