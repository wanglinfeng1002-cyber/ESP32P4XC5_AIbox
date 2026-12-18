**简体中文** | [English](README_EN.md)

# ESP32-P4 MIPI-DSI 屏幕 + LVGL

本仓库的 `mipi_lcd` 分支用于 ESP32-P4X AIbox 多屏适配，支持 LVGL、触摸和 SD 卡 MJPEG 视频。编译时选择一块屏幕，默认使用 **10.2 寸 FL51277 长条屏**（440×1920，RGB888，Sitronix TDDI 触摸）。目标芯片为 ESP32-P4 v3.x。

**33 个可选配置**覆盖 19 种有效分辨率，其中 20 项带触摸、13 项无触摸。按模组完整料号和触摸芯片选屏，同尺寸屏幕可能使用不同的初始化表。

[完整选屏清单与验证记录](docs/branches/mipi_lcd.md) · [选屏头文件](main/lcd_panel_select.h) · [变更记录](CHANGELOG.md)

## 近期新增与更新

相对旧版基线 `56d4b6a0`，本次更新新增以下 9 个可选配置。原有 24 项全部保留。

| 尺寸与模组 | 有效分辨率 | 触摸 | `LCD_PANEL_ACTIVE` 的值 |
| --- | --- | --- | --- |
| 2.8 寸 HL028BWV8541DCT4 | 480×480 | CST836U | `lcd_panel_st7701s_2_8in` |
| 3.4 寸 HL034BHD8893ANT | 800×800 | 无 | `lcd_panel_hl034bhd8893ant` |
| 3.49 寸 HL035BVG8899ANT | 640×480 | 无 | `lcd_panel_jd9365da_3_49in` |
| 4 寸 HL040BHD8904ACT | 720×720 | FT6336U | `lcd_panel_hl040bhd8904act` |
| 4.5 寸 HL045SG001-M | 1024×768 | 无 | `lcd_panel_gh7002_4_5in` |
| 6.9 寸 HD69005C30-V1 | 280×1424 | GT9110 | `lcd_panel_hd69005_6_9in` |
| 7 寸 GX070R-40MT-A1 | 1080×1080 | GT9271 | `lcd_panel_fl5893_7in` |
| 7.6 寸 GX076-30MB-A1 触摸款 | 800×800 | GT911 | `lcd_panel_ili9881c_7_6in_gt911` |
| 11.6 寸 JD9365TX · GXTI116-I4024E30A-01 | 408×1920 | In-Cell | `lcd_panel_jd9365tx_11_6in` |

6.2 寸 AXS15260D 沿用 `lcd_panel_axs15260_6_2in`，更新为 61 MHz，优先探测 CST826。该配置和 7.6 寸 GX076 触摸款已编译，实机显示和触摸待验证。

## 选择屏幕

在 [main/lcd_panel_select.h](main/lcd_panel_select.h) 中只启用一行 `#define LCD_PANEL_ACTIVE`。当前配置如下。

```c
#define LCD_PANEL_ACTIVE   lcd_panel_fl51277_10_2in
```

重新构建并烧录后，核对启动日志中的模组名称。通用面板优先播放 SD 卡视频，测试触摸时请先取出 SD 卡或移走匹配的视频，启动后进入 LVGL widgets。按 BOOT 键（GPIO35）可切换横竖屏。

### 12 寸 GX610 触摸款演示

选择 `lcd_panel_gx610_12in` 后直接进入 1920×140 横屏 Dock。Word、Excel、PowerPoint、Outlook、Photoshop、Illustrator、Premiere Pro 和 Acrobat 图标用于演示触摸，按下时亮起玻璃高光，松手后渐暗。右侧扬声器和太阳按钮打开对应滑条，左侧返回图标可回到 Dock 首页。扬声器滑条用于演示触摸调节。太阳滑条通过 GPIO30 的 LEDC PWM 调节板载背光，范围为 20%～100%。

GX610 无触摸款和其他面板沿用原有 SD 卡视频与 LVGL widgets 流程。

### 7.6 寸 GX076-30MB-A1

800×800 ILI9881C 无触摸款沿用 `lcd_panel_ili9881c_7_6in`，GT911 触摸款选择 `lcd_panel_ili9881c_7_6in_gt911`。两者共用显示时序，默认旋转 180°。1200×1200 的 GX076F 使用独立的 HX8279 驱动，选型见 [GX076 接入说明](docs/ili9881c_7_6in.md)。

### 6.2 寸触摸屏 AXS15260D

- 原生 452×1280，LVGL 默认旋转 90° 至 1280×452。RGB888 双通道各 1000 Mbps，无额外遮边。内部 LDO3 为 DSI PHY 提供 2500 mV。
- APLL 61 MHz，HBP/HSW/HFP 为 90/10/90，VBP/VSW/VFP 为 10/50/250，理论刷新率约 59.76 Hz。启动日志记录 APLL 频率、DPI 帧数和帧间隔。
- 复位 GPIO26，背光 GPIO30 使用 10 kHz、10 位 PWM，亮度 85% 经 Gamma 2.0 映射到 740/1024。VCOM 目标为 0xC8（−2.00 V），寄存器位置待厂家确认，保留原厂初始化数据。
- LVGL 优先探测 CST826（0x15，400 kHz），无应答时尝试原有内置触摸（0x3B，100 kHz）。接线及复位顺序见 [AXS15260 组件说明](components/esp_lcd_axs15260/README.md)。

### 3.4 寸无触摸圆屏 HL034BHD8893ANT

- 独立选项 `lcd_panel_hl034bhd8893ant` 不初始化触摸设备。原有 BOE QV034LDQ-N80 的 RGB565、GT911 版本仍使用 `lcd_panel_jd9365da_3_4in`。
- 接屏前核对供电。模组规格书第 5 页与第 6 页的 IOVCC 范围冲突，第 6 页给出的推荐值为 1.65～1.95 V，绝对上限为 2.5 V。先核对第 5 脚和 RESET 电平，不能按 3.3 V 直接接入。第 7 页背光为 40 mA 恒流，正向电压典型 24 V，范围 22.4～25.6 V。
- 第 5 页将 19/20、22/23 标为 NC，第 11 页机械图标为 D2、D3。本板仅使用 D0、D1 和 CLK。厂家 `3.4-JD9365DA  4lane.txt` 的 194 条 Generic 写入只将第 0 页 0x80 从 0x03 改为 0x01，保留第 1 页 Gamma 和重复选页。补发 DCS 0x3A=0x70，退睡后等 800 ms，开显示后等 40 ms。本次样机已回读 0x80=0x01 和 0x0C=0x70，双通道显示正常。
- 双通道各 750 Mbps。按第 9 页使用 APLL 45 MHz，HSA/HBP/HFP 为 20/20/40。VSA 典型值 4 低于表列下限 6，改用 6/10/24 保持垂直总长。构建 `9297a412` 实测 12 个 DPI 帧间隔共 197120 微秒，约 60.88 Hz，用户确认画面正常、无闪烁。ESP-IDF 6.1 的 APLL 预使能和 Generic 短包路径使用私有接口，升级时复核。

### 4 寸方屏 HL040BHD8904ACT

- 海量视界规格书第 4 页标称 3.95 寸，机械图标注 4.0 TFT，84 × 84 mm 盖板。与 BOE QV040LDQ-N80 的 GT911 屏分开选用。30 针接口使用 10/11、13/14、16/17 脚的 D0、D1、CLK 差分对。模组背光典型值为 12.8 V、40 mA，按实物核对驱动电源。
- 模组标注四通道，P4 只接双通道。以同批提供的《8904ANT------code .txt》作为候选初始化表，208 条写入按 Generic 短包 0x23 发送。仅页 0 寄存器 0x80 由 0x03 改为 0x01，沿用同芯片双通道屏的设置。页 1 的 0x80 保留 0x37。JD9365DA-H3 手册第 26 页说明通道还受 LANSEL1X 影响。本次 ACT 样机已读回 0x80=0x01，用户确认双通道显示正常。
- 按 JD9365DA-H3 第 157 页设置 0x3A=0x70，按模组第 9 页补发 0x11、等待 120 ms、发送 0x29。初版按模组典型值 30 MHz、784×1006 总时序约 38.04 Hz，实物闪烁。构建 752e23d8 保持每通道 750 Mbps，改为 DPI 40 MHz，HSA/HBP/HFP 为 20/20/120，VSA/VBP/VFP 为 6/10/24。实测 12 个 DPI 帧间隔共约 200640 微秒，即 59.81 Hz，用户确认闪烁消失。
- FT6336U 和屏幕共用 GPIO26 复位。本批次实测地址 0x48、ID 0x64，LVGL 模式下优先使用 0x48，再尝试 0x38。按下时输出坐标，无触摸应答时仍继续显示。用实际画面和四角触摸检查显示方向和坐标。

### 2.8 寸圆屏 HL028BWV8541DCT4

- 模组规格书第 4 页标注 2.76 寸，第 13 页标注盖板直径 85 mm。选用独立的 `lcd_panel_st7701s_2_8in`，原 `lcd_panel_st7701_2_76in` 保留给旧款 CST826 屏。
- 按《2.8圆形  新代码.ini》复位后等待 120 ms，依次发送 38 条 DCS 命令。退睡等待 120 ms，开显示等待 50 ms。原表未写 0x3A，按 16.7M 色配置 RGB888 视频流。双通道各 400 Mbps。
- 规格书第 11 页典型时序为 20 MHz，HSA/HBP/HFP 为 20/60/60，VSA/VBP/VFP 为 4/20/20，约 61.56 Hz。HSA 典型值 20 超过表中最大值 8，首版取典型值。第 6 页 IOVCC 推荐 1.8 V，第 13 页接口图标 3.3 V，接线前按实物版本核对。
- 日志分别记录 0x0A 电源状态、0x0C 像素格式和启动 100 ms 的 DPI 帧完成次数。控制器送帧与实际画面分开验收。无匹配视频时进入 LVGL，CST836U 暂按 0x15 的 CST8xx 兼容接口轮询，不再触发 GPIO26 复位。构建 dd880986 已获用户确认显示正常，实机记录到 16 条变化的触摸坐标。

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

### 10.2 寸 FL51277 长条屏

高信 GX1011S20217-TDDI 使用 IVO G102CH 玻璃。按[厂家初始化表及已有实测](main/display/panels/fl51277_10_2in_lcd.c)，P4X 通过寄存器 `0xA4` 将原厂 4 Lane 改为 2 Lane，每通道 1000 Mbps。使用 APLL 71.57 MHz 和 540×2209 总时序，约 60 Hz。LVGL 默认竖屏，触摸地址为 `0x55`。同分辨率的其他模组需核对控制器和双通道支持。

### 11.6 寸 JD9365TX 接线与时序

- GXTI116-I4024E30A-01 原生分辨率为 408×1920，LVGL 默认旋转 90° 至 1920×408。该型号和 5.08 寸屏共用[驱动文件](main/display/panels/jd9365tx_5_08in_lcd.c)，各有独立的选屏项和初始化表。
- **请按主板选择固件。** 本分支的 P4X 使用 GPIO26 复位、GPIO30 背光。POE 的 `maxbright_r1` 使用 GPIO23 复位、GPIO26 背光。即使连接同款屏幕，两块主板的 BIN 也不能混用。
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

本分支使用 **ESP-IDF 6.1**。在仓库根目录的 PowerShell 中执行以下命令。脚本优先读取本机 VS Code 的 `idf.currentSetup`。新克隆的仓库不含 `.vscode/settings.json`，请先打开已激活 ESP-IDF 6.1 的终端，脚本会使用其中的 `IDF_PATH`。

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
$idfPath = $env:IDF_PATH
if (Test-Path -LiteralPath .vscode/settings.json) {
    $settings = Get-Content -Raw -Encoding UTF8 .vscode/settings.json | ConvertFrom-Json
    if ($settings.'idf.currentSetup') { $idfPath = $settings.'idf.currentSetup' }
}
if (-not $idfPath -or -not (Test-Path -LiteralPath "$idfPath\export.bat")) {
    throw '请先激活 ESP-IDF 6.1 或设置 idf.currentSetup'
}
$idfPath = $idfPath.TrimEnd('/', '\')
cmd /c "`"$idfPath\export.bat`" && idf.py build"
```

看到 `Project build complete` 后再烧录。分支自带的 `sdkconfig` 已启用 `CONFIG_LV_FONT_MONTSERRAT_26=y`。若使用独立配置文件，也要启用该字体，因为 GX610 Dock 会随工程一起编译。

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
- 优先匹配 `ysjf_<宽>x<高>_30fps.avi`，随后尝试 `anime_`、`testsrc2_` 和其他匹配的 AVI。当前屏幕优先文件名为 `videos/ysjf_440x1920_30fps.avi`。
- 格式为普通 RIFF AVI、单路 MJPEG 视频、YUVJ420P、无音轨；不支持 OpenDML。上限为 512 MiB、120000 帧、单帧 JPEG 2 MiB。
- 视频正常播放时循环播放，不启动 LVGL 或触摸；无匹配素材或播放失败时回退 LVGL，不格式化 SD 卡。
- [素材工具配置](tools/panel-videos.psd1)预设 15 种分辨率。640×480、1024×768、1080×1080 和 408×1920 需另行准备素材。11.6 寸横屏演示仍使用 `videos/ysjf_408x1920_30fps.avi`。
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
