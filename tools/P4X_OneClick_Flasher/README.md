# ESP32-P4X AIBox 一键烧录工具

ESP32-P4X AIBox 主板的 Windows 量产烧录器，参照 AC792 一键烧录工具的结构实现。界面基于 `.NET 8.0 + WPF`，发布为 Windows x64 自包含单文件，客户电脑不需要安装 .NET、Python 或 ESP-IDF。

流程：检测到 P4 的 USB-Serial-JTAG 串口 → 自动烧录 → 逐段 MD5 校验 → 自动打开串口显示设备日志 → 拔出后等待下一台，可连续量产。

## 构建

先在工程根目录完成固件编译（`idf.py build`），再执行：

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
.\tools\P4X_OneClick_Flasher\build.ps1
```

默认使用 `third_party/esptool/esptool.exe`（该目录不入库）。首次构建前从 [esptool Releases](https://github.com/espressif/esptool/releases) 下载 `esptool-v5.4.0-windows-amd64.zip`（官方 SHA256 `b7f6b9dd…7384be2e`），把其中的 `esptool.exe` 解压到该目录；也可用 `-EsptoolPath` 指定其他路径。脚本会拒绝低于 v5.3.0 的版本。

脚本从 `build/flasher_args.json` 读取烧录分段和 Flash 参数，从分区表找出 NVS 与 PHY 分区并生成全 0xFF 空白段，输出：

- `dist/P4X_AIBox_OneClick_Flasher/`：可直接运行的完整目录。
- `dist/P4X_AIBox_OneClick_Flasher.zip`：交付压缩包。

| 包内文件 | 说明 |
| :--- | :--- |
| `P4X_AIBox_OneClick_Flasher.exe` | 烧录器 |
| `payload/flash_layout.ini` | 芯片、Flash 参数、esptool 附加参数和各分段地址 |
| `payload/*.bin` | bootloader、分区表、NVS/PHY 空白段、应用、assets U 盘镜像 |
| `payload/esptool.exe` | 独立版 esptool |
| `payload/payload.sha256` | 启动时与每次烧录前校验 |
| `firmware-info.ini` | 固件版本、IDF 版本、打包时间，显示在界面上 |

分区或偏移变化后重新执行 `build.ps1` 即可，烧录器本身不写死地址。

## 设备识别

- 只匹配 `USB\VID_303A&PID_1001&MI_00`（P4 内置 USB-Serial-JTAG）。
- 用父复合设备实例 ID 末段的芯片 MAC 区分板子：芯片复位导致串口重新枚举时仍认作同一台。
- 同一 MAC 消失超过 5 秒才视为拔出，再次接入才会重新自动烧录；界面提供“重新烧录当前设备”。
- 其他乐鑫芯片的 JTAG 口同为 `PID_1001`，误插时 esptool 的 `--chip esp32p4` 校验会拒绝写入。

## esptool 版本要求（重要）

本板芯片是 ESP32-P4 **v3.2（ECO7）**。该版本 ROM 有缺陷：冷上电后第一次进下载模式正常，之后再经 USB 复位进入下载模式时，ROM 会重复执行 Flash 上电流程，导致第一次写 Flash 就断流（`Serial data stream stopped`）。量产时板子插上会先跑一遍固件再被复位进下载模式，正好命中这个问题。

esptool 从 v5.3.0 / v4.12.0 开始在连接阶段规避（清 `PMU_DATE_REG`），同时按 v3.x 的 ROM 地址识别 USB-Serial-JTAG 并关闭看门狗。v5.1.0 实测：空片冷启动可以烧录，运行中的板子 4 次全部失败；换成 v5.4.0 后，同一块板连续 3 次重复烧录全部成功。

## esptool 参数

`flash_layout.ini` 使用 `Baud=2000000`，stub 模式默认压缩传输。经 P4 内置 USB-Serial-JTAG 烧录时波特率只是虚拟参数，实测 460800 与 2M 都约 60 秒（应用约 13 秒、8MB assets 约 30 秒），瓶颈是 USB 全速通道；2M 只对外接 USB 转串口芯片生效。

esptool 以 `PYTHONUTF8=1` 运行，避免中文 Windows 下输出按 GBK 编码乱码。

## 成功判定

esptool 退出码为 `0`，且输出中 `Hash of data verified` 的次数不少于分段数。

## NVS 空白段

NVS 与 PHY 校准区写成全 0xFF，等同擦除：清除返修板上的 WiFi 配置和 C5 已烧录标记，新板与返修板首次上电行为一致——P4 会经 SDIO 重新烧录并校验 C5 固件，设备日志中可见该过程。

## 日志

保存在 `C:\ProgramData\P4XOneClickFlasher\logs`：

- `烧录日志_时间_MAC.txt`：完整 esptool 输出。
- `设备日志_时间_MAC.txt`：烧录后串口日志，每行带电脑端时间戳。
- `烧录记录.csv`：时间、MAC、串口、结果、用时，带 BOM 便于 Excel 直接打开。

串口读取直接调用 Win32 API（DTR/RTS 保持释放），没有引入 `System.IO.Ports` NuGet 依赖。
