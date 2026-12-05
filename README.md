# ESP32-P4 MIPI-DSI 屏幕 + LVGL

ESP32-P4 AIbox 多屏适配工程，编译期选择一块 MIPI-DSI 屏幕，支持触摸、LVGL 界面和 SD 卡 MJPEG 视频播放。

[MIPI 面板清单](docs/branches/mipi_lcd.md)列出本分支的 29 个可选配置。

当前选择 **GH7002-01 4.5 寸屏（海量视界 HL045SG001-M / ZH043IA-02A）**，物理分辨率 1024×768，RGB888、双通道 MIPI DSI（`0x20=0x80` 自动 Lane 适配），无触摸。目标芯片为 ESP32-P4 v3.x。

## GX610 触摸款演示

选择 `lcd_panel_gx610_12in` 后直接进入 1920×140 横屏 Dock。Word、Excel、PowerPoint、Outlook、Photoshop、Illustrator、Premiere Pro 和 Acrobat 图标用于演示触摸，按下时亮起玻璃高光，松手后渐暗。右侧扬声器和太阳按钮打开对应滑条，左侧返回图标可回到 Dock 首页。扬声器滑条用于演示触摸调节。太阳滑条通过 GPIO30 的 LEDC PWM 调节板载背光，范围为 20%～100%。

GX610 无触摸款和其他面板沿用原有 SD 卡视频与 LVGL widgets 流程。

## 选择屏幕

修改 [main/lcd_panel_select.h](main/lcd_panel_select.h)，只保留一个生效的选项，然后重新构建：

```c
#define LCD_PANEL_ACTIVE   lcd_panel_gh7002_4_5in
```

全部屏幕选项见该文件。通用面板模式优先播放 SD 卡视频，无匹配视频时启动 LVGL widgets，可按 BOOT 键（GPIO35）切换横竖屏。

### 6.9 寸华迪创显 HD69005C30-V1 接线与时序

- 实机 ID 回读为 `38 21 1F`，扩展命令使用 FL7707N 同族的 `0xB9 = F1 12 87`；厂家表中的旧 ST7703 解锁码无效，已移除其 `0xB1` 并将 `0xB2` 改为 `64 05 78`（600×1424 扫描）。ESP32-P4 使用双通道 MIPI DSI，每通道 750 Mbps，DPI 60 MHz，约 56.4 Hz；退睡后补写 `0xBA`，实机回读首字节 `0x31`。与海量视界 6.9 寸无触摸款不可混用初始化表。
- LCD 30 Pin FPC：4 脚 VCI（2.8 V）、5 脚 IOVCC（1.8 V）、6 脚 RESET、8 脚 PWM。按模组规格和实际转接板核对供电、电平与排线方向。背光典型值 12 V / 40 mA，需用背光驱动供电，不能直接接 GPIO。
- GT9110 接 AIbox 的 GPIO28/29（SDA/SCL）、GPIO27（INT）和 GPIO26（与 LCD 共用 RESET）。程序在复位释放时拉低 INT，选择 7 位地址 `0x5D`，也兼容探测 `0x14`。触摸未配置镜像，落点和显示裁切须实机确认。

### 7 寸 FL5893 圆屏接线与时序

- 厂家 2025-07-29 初始化表虽标注双通道，页 8 的 `0x20=0x13` 实际为四通道。P4 在退睡前覆盖为 `0x33`（双通道、EoTp 开），并跳过同页 `0x2B=0xA0`，保留复位值 `0x21`。启动 DPI 前用 LP 抽检关键页的寄存器，再切回页 0 回读面板状态；`--` 表示未取得响应。
- FL5893 配置使用 1080×1080 RGB888、DPI 60 MHz、720 Mbps/Lane、非突发同步脉冲。HSA/HBP/HFP 为 6/18/24，VSA/VBP/VFP 为 4/16/255，标称约 39.3 Hz。上一版 48 MHz 突发模式已在 P4 显示 LVGL，但画面黑白且偏模糊；用户确认当前配置可正常使用。
- 模组规格书第 11 页的 FPC 5 脚为 RESET，8/9 脚为 D0N/P，11/12 脚为 D1N/P，14/15 脚为 CLKN/P。背光 LEDK 在 31/32 脚，LEDA 在 39/40 脚。规格书给出的背光测试条件为 240 mA，典型正向电压 21 V。
- 触摸为 GT9271（7 位 I²C 地址 `0x5D`，原生 1080×1080）。GPIO26 与 LCD 共用复位，GPIO27 为 INT，GPIO28/29 分别为 SDA/SCL。触摸 X/Y 双轴镜像后，将首个触点作为 LVGL 指针输入；落点待实测确认。
- 1080×1080 RGB888 的有效帧大小为 3,499,200 字节。PPA 使用 ESP-IDF 6.1 分配到的帧尾对齐空间，显示按原始分辨率扫描。

### 11.6 寸 JD9365TX 接线与时序

- 显示参数取自厂家 `11.6_JD9365TX_20261109(5) - 2lane.txt`。初始化寄存器页 0 的 `CC=0x31` 对应 2 Lane。主机采用 RGB888、60 MHz DPI、720 Mbps/Lane、非突发同步脉冲模式，按 HSA/HBP/HFP 20/20/10、VSA/VBP/VFP 2/28/250 得到约 59.6 Hz。
- 厂家《11.6寸MIPI总成》指定 LCD 排线 24 脚为 RESET，20～23 脚依次为 TP_INT、TP_SDA、TP_SCL、TP_RESET，38/39 脚为 3.3 V VCI。也可通过独立 6 Pin 触摸排线接入。转接板需按实际端口引脚核对。
- 背光为 8 串 3 并，规格书典型值 24.8 V、210 mA。转接板背光电源按此模组配置。
- 触摸复用 JD9365TX 的 0x68 I²C 协议与事件式读取，识别芯片后再读取触摸分辨率。
- 固件 `e3ef6d4b` 已在 ESP32-P4 v3.2 上烧录校验。用户确认 11.6 寸屏显示与触摸正常，串口记录到触摸坐标变化和抬手报点。

## 目录结构

```text
main/
├── main.c                    # 启动流程与板级引脚
├── lcd_panel_select.h        # 屏幕选择入口，仅此一份
├── display/
│   ├── lcd_panel.h           # 面板统一接口与描述声明
│   ├── lcd_display.c/.h      # 公共显示刷新、旋转与防撕裂
│   ├── lcd_touch_gt911.c/.h  # 公共 GT911 挂载与失败清理
│   ├── touch_recovery.h      # 事件式触摸读取异常后的释放兜底
│   └── panels/               # 各模组初始化表、时序与同族公共流程
├── lvgl_demo.c/.h            # LVGL widgets 启动与触摸接入
├── rotate_key.c/.h           # BOOT 键（GPIO35）横竖屏切换
└── sd_video_player.c/.h      # SD 卡视频播放
components/                  # 可复用 LCD、触摸芯片驱动
tools/                       # 视频素材与部署工具
```

## 构建与烧录

使用项目 `.vscode/settings.json` 指定的 ESP-IDF 环境，当前为 **6.1**。以下命令在仓库根目录的 PowerShell 中执行：

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
$settings = Get-Content -Encoding UTF8 .vscode/settings.json | ConvertFrom-Json
$idfPath = $settings.'idf.currentSetup'.TrimEnd('/', '\')
cmd /c "`"$idfPath\export.bat`" && idf.py build"
```

### 芯片版本

仓库根目录配置面向 **ESP32-P4 v3.x**。v1.x 与 v3.x 固件不通用，烧录前应核对板卡版本：

| 配置项 | v3.x（当前默认） | v1.x |
| --- | --- | --- |
| `CONFIG_ESP32P4_SELECTS_REV_LESS_V3` | `n` | `y` |
| 最低版本选项 | `CONFIG_ESP32P4_REV_MIN_300=y` | `CONFIG_ESP32P4_REV_MIN_100=y` |
| CPU 频率选项 | `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400=y` | `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_360=y` |

需要修改配置时，将上面构建命令中的 `build` 换为 `menuconfig`，保存后重新构建。`sdkconfig.defaults` 用于维护默认配置；已有 `sdkconfig` 时须检查实际取值，不能仅修改 defaults，也不要删除 `sdkconfig`。

### 烧录与日志

构建成功后，输入实际串口，按本次构建的 `flash_args` 完整烧录：

```powershell
$port = Read-Host '输入实际串口，例如 COM143'
cmd /c "`"$idfPath\export.bat`" && cd /d build && python -m esptool --chip esp32p4 --port $port --baud 460800 --before default-reset --after hard-reset write-flash @flash_args"
cmd /c "`"$idfPath\export.bat`" && idf.py -p $port monitor"
```

不使用 `--diff-with` 增量烧录；使用独立构建目录时，应使用该目录自己的配置和烧录参数。日志默认走 USB Serial/JTAG，monitor 按 `Ctrl+]` 退出。

## AIbox 引脚

引脚在 `main/main.c` 配置；SDMMC 引脚在 `main/sd_video_player.c` 配置。

| 信号 | GPIO |
| --- | --- |
| LCD_RST / TP_RST（共享复位） | 26 |
| LCD_BL（高电平点亮） | 30 |
| TP_SDA / TP_SCL / TP_INT | 28 / 29 / 27 |
| BOOT 横竖屏切换 | 35 |
| SDMMC CLK / CMD | 43 / 44 |
| SDMMC D0 / D1 / D2 / D3 | 39 / 40 / 41 / 42 |

MIPI-DSI 使用芯片专用 PHY 引脚；DSI PHY 使用 LDO3，SD 卡使用 LDO4。

## SD 卡视频

- 素材直接放在 SD 卡 `videos/` 目录，分辨率必须与面板物理分辨率一致。
- 优先匹配 `ysjf_<宽>x<高>_30fps.avi`，随后尝试 `anime_`、`testsrc2_` 和其他匹配的 AVI。当前屏幕优先文件名为 `videos/ysjf_1024x768_30fps.avi`。
- 格式为普通 RIFF AVI、单路 MJPEG 视频、YUVJ420P、无音轨；不支持 OpenDML。上限为 512 MiB、120000 帧、单帧 JPEG 2 MiB。
- 视频正常播放时循环播放，不启动 LVGL 或触摸；无匹配素材或播放失败时回退 LVGL，不格式化 SD 卡。
- 素材工具共用 `tools/panel-videos.psd1`，目前预设 15 种物理分辨率。新增的 408×1920 和 1080×1080 可另行准备同分辨率素材。
- 测试素材生成工具：`tools/generate-panel-test-videos.ps1`；现有素材准备与复制工具：`tools/prepare-ysjf-videos.ps1`、`tools/copy-ysjf-to-sd.ps1`。路径、盘符和 FFmpeg 参数按实际环境设置。
- 板上 SD 卡的 USB 上传与自动部署见 [存储桥说明](tools/usb_sd_bridge/README.md)。

## 新增屏幕

1. 在 `main/display/panels/` 添加 `xxx_lcd.c/.h`，实现面板初始化、触摸挂载并导出 `lcd_panel_desc_t`。
2. 在 `main/display/lcd_panel.h` 添加描述声明。
3. 在 `main/CMakeLists.txt` 的 `SRCS` 登记源码。
4. 在 `main/lcd_panel_select.h` 添加选项；新增物理分辨率时同步更新 `tools/panel-videos.psd1`，构建后进行实机验证。

公共显示采用 LVGL DIRECT 渲染、PPA 旋转和 DPI 双帧缓冲同步。视频回退时先交接扫描缓冲；同步等待超过 250ms 后放弃本次提交，500ms 后重试。事件式触摸读取异常持续 300ms 后补发释放事件，正常静止长按不按空闲时间释放。各屏初始化表、时序及特殊兼容处理见对应适配源码，包含 FL51277 的 APLL 71.57MHz 配置；升级 ESP-IDF 时需复核源码标注的私有接口与驱动行为。

## 关键配置

- PSRAM：HEX 模式、200MHz、XIP；L2 Cache 为 256KB、128B Cache line。
- 保留 `CONFIG_IDF_EXPERIMENTAL_FEATURES=y`、`CONFIG_COMPILER_OPTIMIZATION_PERF=y`、`CONFIG_FREERTOS_HZ=1000`、`CONFIG_FREERTOS_TIMER_TASK_STACK_DEPTH=4096`；当前关闭任务看门狗。
- LVGL 任务栈至少 16KB，界面操作应在 `lvgl_port_lock()` 内执行；由 `esp_lvgl_port` 初始化 LVGL。
- 离线回归：在 IDF 环境中运行 `python tools/test-deploy-video.py -v`；显示、触摸与 AXS 命令故障注入运行 `python tools/test-lcd-recovery.py --cc <主机GCC路径>`，均不访问设备。
