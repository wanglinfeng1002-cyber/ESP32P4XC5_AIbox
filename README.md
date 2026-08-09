# Sila P4+C5 Codex Pet USB 终端

本分支把参考工程 `E:\ESP32P4\esp32p4_6.2in_axs15260d` 的 Codex Pet USB 应用移植到 Sila P4+C5 AIbox。参考基线为 `codex-pet-usb` 分支提交 `e576444`；显示、触摸、电源和音频按当前 AIbox 硬件重新适配，没有直接沿用参考板 GPIO。

## 当前功能

- AXS15260D 6.2 寸 MIPI-DSI 显示，物理分辨率 452×1280，应用横屏 1280×452。
- LVGL 9.5 Codex Pet 界面，内置 8 套宠物形象、消息中心和一周剩余额度显示；不再显示已取消的 5 小时窗口，横屏左侧宠物及其右上气泡已同步下移 16 像素。
- USB CDC + MSC 复合设备：上位机通过 CDC 推送 Codex 事件，同时向 Windows 提供内置驱动 U 盘。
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

显示沿用已知可用 AXS15260D 组合：LVGL 内部色深 16 位，面板和显示层使用 RGB888；显示缓冲位于 PSRAM，双缓冲、软件旋转，`avoid_tearing=false`。应用在创建界面前设置 `LV_DISPLAY_ROTATION_90`。针对 `esp_lvgl_port 2.7.2` 显示注册返回后会释放内部递归锁的时序，主任务用外层 LVGL 锁覆盖“注册显示 + 初始旋转”，避免 LVGL 任务在两者之间抢占。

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

## 驱动 U 盘

- 设备保持 `VID:PID=303A:4001`，接口 0/1 为 CDC，接口 2 为 MSC 大容量存储。
- `assets` FAT 分区位于 `0x810000`，大小 `0x7F0000`，随 `idf.py flash` 自动烧录。
- U 盘镜像只取 `usb_driver_disk/`，不会把 `assets/codex_pets/` 等开发素材打进 Flash。
- 盘内直接包含 `xfz1986_usb_graphic.inf`、已签名的 CAT、UMDF DLL、`install_driver.cmd`、安装说明和图标，不再使用来源口径不清晰的外层 EXE 安装包。
- 副屏驱动只匹配 `USB\VID_303A&PID_2987` 或 `USB\VID_303A&PID_2986&MI_00`；当前 Codex Pet 的 `PID_4001` 使用 Windows 内置 CDC/MSC 驱动，不会绑定副屏驱动。
- 一周剩余额度由上位机调用 Codex 官方 app-server 的 `account/rateLimits/read` 获取，只采用 `limitId=codex` 且窗口为 10080 分钟的账号周额度；模型专属额度不会再被误显示为账号周额度。
- Windows 商店版 Codex 核心程序不能被外部进程原地执行时，上位机会按版本复制到 `%USERPROFILE%\.codex_pet_host\runtime\codex-app-server.exe` 后读取额度。

## 验证状态

- 源码与板级适配：已移植。
- ESP-IDF 5.5.4 构建：已通过，输出包含 `Project build complete`。
- COM10 烧录：已通过，ESP32-P4 rev v1.3，Bootloader、分区表和应用镜像哈希校验通过。
- 串口启动：已确认 32 MiB PSRAM、AXP2101、MIPI DSI、AXS15260D、LVGL 场景、触摸固件 `0x0013`、GPIO27 INT、USB CDC 和 ES8389/I2S 初始化成功。
- USB CDC：已收到电脑端 `token_count`、`pet_avatar`、`ping` 和 `function_call` 事件，界面刷新日志正常。
- 周额度：2026-08-09 实测官方账号周剩余为 95%，重置日期为 8 月 16 日；板端串口已确认 `weekly=95%/8月16日`。
- USB MSC：Windows 已将同一 `VID:PID=303A:4001` 的接口 2 枚举为 8.22 MB FAT 可移动盘；旧 EXE 已移除，盘内 INF/CAT/DLL 与源文件 SHA-256 一致，CAT 签名状态为 `Valid`。
- 屏幕方向与颜色、实际触摸坐标、左右喇叭出声效果仍需人工观察或操作确认；不能仅凭初始化日志判定物理效果。
