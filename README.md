# ESP32-P4 MIPI-DSI 屏幕 + LVGL

ESP32-P4 驱动 ST7703（方/圆）、AXS15260、ST7701、GX610、JD9366、JD9366TC、JD9365、JD9365DA、JD9365TN、FL7703、FL7707N 和 FL51277 等 MIPI-DSI 屏，用 LVGL 显示 `lv_demo_widgets`（12 寸 GX610 条形屏带触摸时为桌面钢琴，无触摸时为条形屏展示界面）。各屏共用同一 DSI 接口与 AIbox 控制引脚，编译期选择一块屏；BOOT 键（GPIO35）运行时切换横竖屏。

## SD 卡 MJPEG 测试视频优先播放

当前选中 FL7707-G5 6.9 寸长条屏（海量视界 HL070BFW8639ANT），可见分辨率 280×1424。启动时先初始化 LCD，再挂载 SDMMC Slot 0（CLK43、CMD44、D0..D3=39..42，LDO4），不格式化 SD 卡。所有素材直接放在 SD 卡的 `videos` 根目录，不创建型号子目录。优先读取 `ysjf_<宽>x<高>_30fps.avi`，随后尝试旧二次元素材、测试图案及目录内其他 MJPEG AVI，按实际视频轨与 JPEG 帧分辨率匹配。当前对应素材为 `videos/ysjf_280x1424_30fps.avi`。

使用 ESP32-P4 硬件 JPEG 解码器输出 RGB565/BGR888，通过 DPI 双/三缓冲显示；ST7701S 4.58 寸和 FL7707 6.9 寸均为三缓冲，为旧缓冲退出扫描留出余量。匹配且可解码时不启动 LVGL、不创建触摸输入设备。视频持续循环，每轮结束立即从第 1 帧开始；无匹配素材或播放失败时释放资源并回退 LVGL。原生视频不套用 LVGL 初始旋转。ST7701S 按 480 列 DPI 的第 80～399 列显示；FL7707 6.9 寸按 600 列 DPI 的第 0～279 列显示。JPEG 解码输出按 MCU 块补齐到 16 像素，复制时裁掉补齐区，未接出的 DPI 列保持黑色。FATFS 已启用堆分配的长文件名支持。

测试图案素材为 MJPEG AVI、YUVJ420P（JPEG 全范围 YUV420 采样）、30 FPS、10 秒、300 帧、无音轨，保留 testsrc2 原生图案、时间和帧号；当前影视飓风素材为 986 帧、约 32.867 秒。播放器按 AVI rate/scale 节拍播放，并记录每轮实际帧数、耗时和 FPS。普通 RIFF AVI 限制为单视频流、最多 120000 帧、文件不超过 512 MiB，单 JPEG 不超过 2 MiB；不支持带音轨或 OpenDML 多段 AVI。

### 无触摸配置与素材

按面板描述中的 `touch_attach=NULL`，共 11 款无触摸配置（JD9365TN 9.3 寸与 JD9366TC 10.25 寸后来加了 In-Cell 触摸，视频按分辨率匹配、与触摸无关，仍保留在表中）；视频都直接放在 `videos/`：

| 配置 | 屏幕 | 分辨率 |
| --- | --- | --- |
| `st7701_2_1in` | ST7701 2.1 寸 | 480×480 |
| `gx610_12in_notouch` | GX610 12 寸无触摸版 | 140×1920 |
| `jd9365_10_1in` | JD9365 10.1 寸 | 800×1280 |
| `st7703_4in_round` | ST7703 4 寸圆屏 | 720×720 |
| `jd9365_5in` | JD9365 5 寸 | 720×1280 |
| `fl7707n_9_2in` | FL7707N 9.2 寸 | 462×1920 |
| `jd9365tn_9_3in` | JD9365TN 9.3 寸 | 600×1600 |
| `jd9366tc_10_25in` | JD9366TC 10.25 寸 | 720×1920 |
| `st7701s_4_58in` | ST7701S 4.58 寸 | 320×960 |
| `fl7707_6_9in` | FL7707 6.9 寸 | 280×1424 |
| `gc9503_6_36in` | GC9503 6.36 寸 | 360×960 |

### Windows PowerShell 生成与核对

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
& 'D:\Embedded\tools\mjpeg转换工具3.0\ffmpeg.exe' -f lavfi -i 'testsrc2=size=280x1424:rate=30:duration=10' -frames:v 300 -an -c:v mjpeg -threads 1 -q:v 3 -pix_fmt yuvj420p -f avi testsrc2_280x1424_30fps_10s.avi
& 'D:\Embedded\tools\mjpeg转换工具3.0\ffprobe.exe' -v error -count_frames -show_entries 'stream=codec_name,width,height,pix_fmt,r_frame_rate,avg_frame_rate,nb_read_frames:format=duration' -of json testsrc2_280x1424_30fps_10s.avi
./tools/generate-panel-test-videos.ps1 -SdDrive G:
```

批量脚本生成全部 10 款到 `.cache/mjpeg-videos`，实际解码计数后核对参数；复制到 SD 卡 `videos` 根目录后校验 SHA256。盘符以读卡器当前挂载结果为准。报告为 `.cache/mjpeg-videos/视频核对报告.json`，卡上副本为 `videos/视频核对报告.json`。宿主测试 `tools/test-mjpeg-video.c` 覆盖全部 3000 帧的 AVI 索引、JPEG 边界与损坏文件拒绝。此前 H.264 MP4 素材已替换为 MJPEG AVI。

### 烧录注意

当前素材通过 `tools/prepare-ysjf-videos.ps1` 准备：使用[影视飓风官网](https://www.ysjf.com/index)首页自动播放的横幅视频，原片为 2880×1440、30 FPS、986 帧。保留全片，转换为上述 10 种分辨率的 MJPEG AVI，每份 986 帧、约 32.867 秒、YUVJ420P，无音轨；等比放大后居中裁切填满屏幕，不拉伸画面。极窄屏会裁掉较多左右内容。所有文件直接放在 `videos` 根目录，命名为 `ysjf_<宽>x<高>_30fps.avi`，来源记录在 `ysjf_source.txt`，参数和摘要记录在 `ysjf_manifest.json`。

SD 卡在电脑读卡器中时，执行 `./tools/copy-ysjf-to-sd.ps1 -SdDrive G:` 直接复制并做 SHA256 读回校验；全部新文件校验成功后才清理与工程缓存摘要一致的旧素材。SD 卡在主板中时，使用下述 USB 自动部署流程。

本次已将 10 份影视飓风素材及来源、核对报告写入读卡器中的 `G:\videos` 根目录，全部 SHA256 读回校验通过，旧测试视频和 Morevna 素材已清理。此前 320×960 播放固件已完整烧录并校验通过，在 COM143 上确认选中 `ysjf_320x960_30fps.avi`、跳过 LVGL，连续三轮均完整显示 986 帧，每轮 32.87 秒、实际 30.00 FPS。验证日志：`build/影视飓风320x960实机验证.log`。SD 卡在读卡器时，主板 SD 初始化会超时并显示 LVGL；插回主板后需要重启。

当前已切换并烧录 FL7707-G5 6.9 寸固件，选中 `ysjf_280x1424_30fps.avi`、跳过 LVGL，连续两轮均完整显示 986 帧，每轮 32.87 秒、实际 30.00 FPS。第三轮采集时调试 USB 断开，未取得第三轮日志；用户随后确认可用。验证日志：`build/6.9寸烧录与播放验证.log`。其余 8 种分辨率已完成素材解码与参数核对，尚未换屏实测。

10 种分辨率的素材包为 `.cache/素材包/影视飓风_10种分辨率_MJPEG.zip`，包含全部视频、来源说明和核对报告；ZIP 内各视频 SHA256 已再次与报告核对。解压到 SD 卡根目录后，文件直接位于 `videos` 目录，不创建型号子目录。

两个视频播放完整烧录 BIN 位于 `.cache/固件包`：`ESP32P4_FL7707_6.9_280x1424_MJPEG.bin` 为 FL7707-G5 6.9 寸、280×1424 播放固件，`ESP32P4_ST7701S_4.58_320x960_MJPEG.bin` 为 ST7701S 4.58 寸、320×960 播放固件。两种面板分别选择后执行 `idf.py build`，按各自构建时的 `flasher_args.json` 合并 bootloader、分区表和应用，并逐段核对内容；打包完成后工程配置与主构建目录恢复为 6.9 寸。本次只生成文件，未重新烧录设备。两个文件均从 `0x0` 烧录，参数为 ESP32-P4、16MB、DIO、80MHz。合并 BIN 的空白填充会覆盖 NVS 配置区域，SD 卡素材保留；不能按应用地址 `0x10000` 烧录。`ESP32P4_两个固件.zip` 包含这两个播放 BIN、烧录说明与 SHA256 校验报告，不包含 USB 存储固件。

播放器优先选择同分辨率的 `ysjf_` 素材，再尝试旧 `anime_` 素材和 `testsrc2_` 测试图案，最后扫描其他 AVI 并核对视频实际尺寸。ST7701S 4.58 寸和 FL7707 6.9 寸启用 DPI 三帧缓冲，其他面板保留双缓冲兼容。

`tools/deploy-video.py` 自动执行“存储桥固件 → USB 上传与 SD 卡读回 SHA256 校验 → 清理指定旧素材 → 播放固件 → 连续三轮循环验证”。临时工程位于 `tools/usb_sd_bridge`，拥有独立构建目录且禁止格式化 SD 卡。没有连接高速 OTG 接口、电脑未枚举出磁盘时，自动流程使用独立 USB-JTAG 通道上传，无需人工拔卡；上传失败也会恢复播放固件。`--remove` 只能删除 `videos` 根目录中的指定文件，全部上传校验成功后才执行；`--expected-video` 核对实机选中的素材，避免误把旧视频循环当成验证成功。命令在当前 ESP-IDF Python 环境中执行：

```powershell
./tools/prepare-ysjf-videos.ps1
$files=@(Get-ChildItem .cache/ysjf/ysjf_*.avi | ForEach-Object FullName)
$files+=@('.cache/ysjf/ysjf_source.txt','.cache/ysjf/ysjf_manifest.json')
& 'C:\Espressif\python_env\idf6.1_py3.13_env\Scripts\python.exe' tools/deploy-video.py --port COM143 --expected-video ysjf_280x1424_30fps.avi --monitor-seconds 150 --log-name '影视飓风自动部署.log' @files
```

此前 Morevna 二次元素材在 320×960 屏上已完成实测，连续 3 轮每轮显示 600 帧，耗时 20.00 秒、实际 30.00 FPS，没有启动 LVGL。采用三缓冲、40 MHz SD 读取、POSIX 批量帧读取与首次清零显示余量，避免 stdio 预读导致反向定位重走 FatFs 簇链，以及每帧重复清空整块 PSRAM。热插卡后初始化超时会有限重试 3 次。该次最终播放验证为 `build/320x960二次元播放优化.log`。其他屏幕型号仍需各自实测帧率。

本机 esptool 增量烧录出现校验失败后，整包重试可能沿用最后一个增量块偏移，造成设备无法启动。已实测使用完整烧录命令恢复；后续烧录不使用 `--diff-with`，严格按 `build/flasher_args.json` 写入 bootloader 0x2000、分区表 0x8000、应用 0x10000。

## 架构：面板描述表

一块屏 = 一份 `lcd_panel_desc_t`（见 `main/lcd_panel.h`）：把显示接入参数（分辨率 / 色彩格式 / 初始旋转 / 任务栈）+ 面板初始化函数 + 触摸挂载函数打包成一个结构体。每块屏在自己的 `.c` 里填一份并导出，通用代码只认这个结构体，**没有分散的 `#if`**。

| 文件 | 作用 |
| :--- | :--- |
| `main/lcd_panel.h` | 面板抽象 `lcd_panel_desc_t` + 各屏 `extern` 声明 |
| `main/st7703_4in_lcd.c/.h` | 4 寸 ST7703 面板初始化 + GT911 触摸，填 `lcd_panel_st7703_4in` |
| `main/axs15260_6_2in_lcd.c/.h` | 6.2 寸 AXS15260 面板初始化 + 内置触摸，填 `lcd_panel_axs15260_6_2in` |
| `main/st7701_2_76in_lcd.c/.h` | 2.76 寸 ST7701 面板初始化 + CST826 触摸，填 `lcd_panel_st7701_2_76in` |
| `main/st7701_2_1in_lcd.c/.h` | 2.1 寸 ST7701 面板初始化（无触摸），填 `lcd_panel_st7701_2_1in` |
| `main/gx610_12in_lcd.c/.h` | 12 寸 GX610 面板初始化 + TW31xx 触摸，填 `lcd_panel_gx610_12in`；同文件导出无触摸版 `lcd_panel_gx610_12in_notouch` |
| `main/jd9366_10_1in_lcd.c/.h` | 10.1 寸 JD9366 面板初始化 + JD9366T BackDoor 触摸，填 `lcd_panel_jd9366_10_1in` |
| `main/jd9365_10_1in_lcd.c/.h` | 10.1 寸 JD9365 面板初始化（无触摸），填 `lcd_panel_jd9365_10_1in` |
| `main/jd9365_5in_lcd.c/.h` | 5 寸 JD9365 8862A 面板初始化 + FT6336U 触摸，填 `lcd_panel_jd9365_5in` |
| `main/jd9365tx_5_08in_lcd.c/.h` | 5.08 寸 IVO G050PH + JD9365TX 面板初始化及 Jadard In-Cell 触摸（2 Lane 主机适配），填 `lcd_panel_jd9365tx_5_08in` |
| `main/fl7703_4in_lcd.c/.h` | 4 寸 FL7703 面板初始化 + FT6336U 触摸，填 `lcd_panel_fl7703_4in` |
| `main/st7703_4in_round_lcd.c/.h` | 4 寸 ST7703 圆屏（8685 模组，无触摸），填 `lcd_panel_st7703_4in_round` |
| `main/fl7707n_9_2in_lcd.c/.h` | 9.2 寸 FL7707N 长条屏 AV092K5U-N10（462×1920，无触摸），填 `lcd_panel_fl7707n_9_2in` |
| `main/jd9365da_3_4in_lcd.c/.h` | 3.4 寸 JD9365DA-H3（BOE QV034LDQ-N80，800×800）+ GT911 触摸，填 `lcd_panel_jd9365da_3_4in` |
| `main/jd9365da_4in_lcd.c/.h` | 4 寸 JD9365DA-H3（BOE QV040LDQ-N80，720×720）+ GT911 触摸，填 `lcd_panel_jd9365da_4in` |
| `main/jd9365tn_9_3in_lcd.c/.h` | 9.3 寸 JD9365TN 长条屏（天马 TM093XYKS01-00 / 高信 GX093-I4018E30A-05，600×1600）+ In-Cell 触摸，填 `lcd_panel_jd9365tn_9_3in` |
| `main/jd9366tc_10_25in_lcd.c/.h` | JD9366TC 720×1920 长条屏 + JD9366T In-Cell 触摸：10.25 寸（INX A325）填 `lcd_panel_jd9366tc_10_25in`，12.3 寸（高信 GX123-40MB-A1+INCELL）填 `lcd_panel_jd9366tc_12_3in`，两者只差厂家初始化表 |
| `main/fl51277_10_2in_lcd.c/.h` | 10.2 寸 FL51277 TDDI 长条屏（高信 GX1011S20217，IVO G102CH，440×1920）+ Sitronix TDDI 触摸，填 `lcd_panel_fl51277_10_2in` |
| `main/fl7707_6_9in_lcd.c/.h` | 6.9 寸 FL7707-G5 长条屏（海量视界 HL070BFW8639ANT，280×1424 裁切屏，无触摸），填 `lcd_panel_fl7707_6_9in` |
| `main/st7701s_4_58in_lcd.c/.h` | 4.58 寸 ST7701S 长条屏（海量视界 HL046AQV8844ANT / AUO H458VAT01，320×960，无触摸），填 `lcd_panel_st7701s_4_58in` |
| `main/gc9503_6_36in_lcd.c/.h` | 6.36 寸 GC9503 长条屏（JBS636VAN01-P2，360×960，无触摸），填 `lcd_panel_gc9503_6_36in` |
| `main/rotate_key.c/.h` | BOOT 键（GPIO35）横竖屏切换，面板无关的通用模块 |
| `main/ui_piano.c/.h` + `main/piano_audio.c/.h` | 条形屏桌面钢琴 UI + ES8389 实时合成发声（`LVGL_APP_PIANO` 开关） |
| `main/ui_strip.c/.h` | 无触摸条形屏展示界面（`LVGL_APP_STRIP` 开关） |
| `main/lcd_display.c/.h` | 防撕裂显示（所有屏共用）：LVGL 整屏 DIRECT 渲染 + PPA 按脏区旋转写后台帧缓冲 + DPI 双帧缓冲场同步切换，见下文「防撕裂显示链路」 |
| `main/lvgl_demo.c/.h` | 通用 `lvgl_start(desc, …)`：按描述表创建防撕裂显示 + 触摸 + `lv_demo_widgets`；仅 `LVGL_DEMO_BENCHMARK`/`LVGL_APP_PIANO`/`LVGL_APP_STRIP` 三个应用级开关，无面板相关 `#if` |
| `main/lcd_panel_select.h` | 用 `#define LCD_PANEL_ACTIVE lcd_panel_xxx` 选当前屏 |
| `main/main.c` | 统一配置 6 个信号 → `pd->lcd_init` → 可选 `touch_prepare` → `lvgl_start` |

### 换屏 / 加新屏

- **换屏**：改 `main/lcd_panel_select.h` 里 `LCD_PANEL_ACTIVE` 指向 `lcd_panel_st7703_4in` / `lcd_panel_axs15260_6_2in` / `lcd_panel_st7701_2_76in` / `lcd_panel_st7701_2_1in` / `lcd_panel_gx610_12in` / `lcd_panel_gx610_12in_notouch` / `lcd_panel_jd9366_10_1in` / `lcd_panel_jd9365_10_1in` / `lcd_panel_jd9365_5in` / `lcd_panel_jd9365tx_5_08in` / `lcd_panel_fl7703_4in` / `lcd_panel_st7703_4in_round` / `lcd_panel_fl7707n_9_2in` / `lcd_panel_jd9365da_3_4in` / `lcd_panel_jd9365da_4in` / `lcd_panel_jd9365tn_9_3in` / `lcd_panel_jd9366tc_10_25in` / `lcd_panel_jd9366tc_12_3in` / `lcd_panel_fl51277_10_2in` / `lcd_panel_fl7707_6_9in` / `lcd_panel_st7701s_4_58in` / `lcd_panel_gc9503_6_36in`，重新编译。
- **加新屏**：① 写一个 `xxx_lcd.c`（实现 `lcd_init`/`touch_attach`，填一份 `lcd_panel_desc_t`）；② 在 `main/lcd_panel.h` 加一行 `extern`；③ 在 `lcd_panel_select.h` 指向它。**其他文件一律不动。**

依赖：`waveshare/esp_lcd_st7703`、本地 `components/esp_lcd_axs15260`、本地 `components/esp_lcd_gx610`、本地 `components/esp_lcd_jd9366` + `components/esp_lcd_touch_jd9366`、本地 `components/esp_lcd_jd9365`、本地 `components/esp_lcd_fl7703` + `components/esp_lcd_touch_ft6336u`、`lvgl/lvgl 9.5.0`、`espressif/esp_lvgl_port ~2.7`、`espressif/esp_codec_dev ~1.5`（钢琴发声）和各屏触摸组件。FL7707N（9.2 寸）复用 `components/esp_lcd_fl7703` 组件（同族命令通道，只换初始化表与时序）。LVGL 由 `esp_lvgl_port` 后台任务驱动（只用其任务 / 心跳 / 锁），显示由 `main/lcd_display.c` 自管。

## 引脚（本板 AIbox，各屏共用，统一在 `main.c` 配置）

| 信号 | P4 GPIO |
| :--- | :--- |
| LCD_RST / TP_RST | IO26（LCD 与触摸共用复位） |
| LCD_BL（背光，高=亮） | IO30 |
| TP_SDA | IO28 |
| TP_SCL | IO29 |
| TP_INT | IO27 |

MIPI DSI 数据/时钟为 P4 专用 DSI PHY 引脚（非普通 GPIO）。

GX610 的 TW31xx 触摸在 GPIO28/29 上使用 100kHz I2C；当前板卡独立扫描实测 0x0C 为触摸、0x34 为 AXP2101。驱动启动时直接执行范例的 `1..126` 全地址扫描，再确认 0x0C/0x14，并按厂家 `tpIntPullEnable=0` 把 GPIO27 配成无内部上下拉、低有效下降沿的 INT。
GPIO26 通过板级连接同时驱动 LCD_RST 与 TW3118 TP_RST。工程释放共享复位后等待 10ms，立即创建触摸 I2C/INT，再继续约 630ms 的 LCD 命令初始化；触摸驱动不会再次配置或翻转共享复位脚。GPIO27 为高时实时任务只做 1ms 电平监测，不访问事件寄存器；捕获下降沿或低电平后立即读取 `0x0000`，Event=5 时读取触摸载荷，校验 CRC 并写 `0x10FF=0x01` DONE。诊断版本只打印前 10 帧的事件头、载荷、CRC、X/Y/ID/Stat 和 DONE，随后继续正常处理但停止原始包日志。LVGL 只读取缓存坐标。

| | ST7703（4 寸） | ST7703 圆屏（4 寸） | AXS15260（6.2 寸） | GX610（12 寸） | JD9366（10.1 寸） | JD9365（10.1 寸） | FL7703（4 寸） | JD9365TX（5.08 寸） | FL7707N（9.2 寸） | JD9365DA（3.4 寸） | JD9365DA（4 寸） | JD9365TN（9.3 寸） | JD9366TC（10.25 寸） | FL7707-G5（6.9 寸） | ST7701S（4.58 寸） |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| 分辨率 | 720×720 | 720×720（圆形显示区） | 452×1280（横屏旋转 90° → 1280×452） | 140×1920（横屏旋转 90° → 1920×140） | 800×1280（竖屏） | 800×1280（竖屏） | 720×720 | 720×720 | 462×1920（开机竖屏，BOOT 键切横屏） | 800×800 | 720×720 | 600×1600（开机竖屏，BOOT 键切横屏） | 720×1920（开机竖屏，BOOT 键切横屏） | 280×1424（DPI 每行 600，可见区第 0～279 列） | 320×960（DPI 每行 480，可见区第 80～399 列） |
| DSI | 2-lane / 480Mbps，DPI 46MHz | 2-lane / 480Mbps，DPI 49MHz | 2-lane / 1000Mbps，DPI 48MHz | 2-lane / 500Mbps，DPI 25.38MHz | 2-lane / 1000Mbps，DPI 80MHz | 2-lane / 1500Mbps，DPI 80MHz | 2-lane / 750Mbps，DPI 50MHz | 2-lane / 750Mbps，DPI 40MHz | 2-lane / 750Mbps，DPI 80MHz（≈56.7Hz） | 2-lane / 750Mbps，DPI 48MHz（≈60.0Hz） | 2-lane / 750Mbps，DPI 40MHz（≈59.8Hz） | 2-lane / 750Mbps，DPI 80MHz（≈60.0Hz） | 2-lane / 1000Mbps，DPI 80MHz（≈47.23Hz） | 2-lane / 750Mbps，DPI 60MHz（≈56Hz） | 2-lane / 400Mbps，DPI 34.29MHz（≈61Hz） |
| 色彩 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB888 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB888 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 |
| 触摸 | GT911 | 无 | AXS15260（内置） | TW31xx（内置） | JD9366T（I2C1，地址 0x68） | 无 | FT6336U（地址 0x48） | Jadard In-Cell（I2C0，地址 0x68） | 无 | GT911 | GT911 | 无 | 无 | 无 | 无 |

> FL7707-G5（6.9 寸海量视界 HL070BFW8639ANT）为 280×1424 裁切屏，无触摸，初始化序列来自厂家《6.9 N80-2000_code_.txt》。**黑屏根因**：`0xBA` 首字节写 `0x31`（2 Lane）后，执行 `0x11` 退出睡眠时 IC 会把它重新载入为 OTP 默认 `0x33`（4 Lane），面板按 4 Lane 解析视频而全黑——此时屏 ID、`0x0A=0x9C` 回读都正常，连 DCS `0x23` 全像素点亮也不亮，极易误判为硬件问题；修复为在 `0x11` 之后重新解锁并补写 `0xBA`。**裁切映射**（DSI 硬件彩条实测）：IC 每行扫描 600 像素，面板只保留第 0～279 列、1424 行全部可见、无旋转，故 `dpi_h_res=600` / `dpi_x_offset=0`，LVGL 按 280×1424 绘制。时序 HSA/HBP/HFP=30/60/40、VSA/VBP/VFP=3/15/15，DPI 60MHz 约 56Hz。驱动内保留厂家寄存器回读、`0xBA` 写法探测与彩条诊断开关（默认关闭）。2026-10-12 用户确认实物画面正常完整。

> ST7701S（4.58 寸海量视界 HL046AQV8844ANT，面板 AUO H458VAT01）为 320×960 IPS 长条屏，无触摸。初始化序列来自厂家《ST7701S_AUO4.58IPS(H458VAT01)_320960-G2.2_FW V1.2.INI》，`0x3A` 由 `0x66` 改为 `0x55`（DSI 走 RGB565）。**源极偏移**：ST7701S 按 480 列排布，面板 320 列接在第 80～399 列——只发 320 列时一侧被裁 80 列、另一侧 80 列为噪点。因此 DPI 每行发 480 像素，`lcd_panel_desc_t` 新增 `dpi_h_res=480` / `dpi_x_offset=80`，由 `lcd_display.c` 把 LVGL 的 320×960 画面经 PPA 写到帧缓冲第 80 列起（其余列保持黑色）。时序按规格书 HSW/HBP/HFP=20/20/40、VSW/VBP/VFP=2/17/14，DPI 34MHz（实为 34.29MHz）约 61Hz。2026-10-12 用户确认实物画面正常。

> GC9503（6.36 寸 JBS636VAN01-P2）为 360×960 IPS 长条屏，无触摸，MIPI 2 Lane，VDD 3.3V；背光 3 串 4 并 12 颗 LED，VF 16.8～19.2V / 80mA，需板载背光升压支持。初始化序列来自厂家《6.36_正扫》《6.36反扫》，39 条命令，两份只差 `0x80` / `0xB1` / `0x6D` 三条扫描方向寄存器，用 `GC9503_6_36IN_REVERSE_SCAN`（默认 0 = 正扫）选择；厂家序列为 MTK push_table 格式，按 DCS 写经 DBI 命令口下发，另补发 DCS `0x3A=0x55`（厂家序列未设像素格式），共 40 条。厂家标注「MIPI CLK 200Mbps」与 360 列 RGB565 每 Lane 约 199Mbps 吻合，因此默认全链路 RGB565。**源极偏移（2026-10-19 实测）**：只发 360 列时一侧被裁约 60 列、另一侧约 60 列为杂色——GC9503 源极按 480 列排布，面板 360 列接在第 60～419 列；与 ST7701S 4.58 寸同法，DPI 每行发 480 像素（`dpi_h_res=480`、`dpi_x_offset=60`）。时序保持厂家 HS/HBP/HFP=8/20/20、VS/VBP/VFP=2/20/32（htotal 528 / vtotal 1014），DPI 取 30MHz（240MHz 整数 8 分频）约 56Hz：取 25MHz 时 IDF 6.1 会改为 24MHz 并把 HFP 从 20 压到 4。Lane 速率 400Mbps。画面颠倒改 `GC9503_6_36IN_REVERSE_SCAN`；颜色异常试 `GC9503_6_36IN_RGB888=1`；黑屏先开 `GC9503_6_36IN_TEST_PATTERN=1` 看 DSI 链路，再查背光升压；左右仍有错位时微调 `GC9503_6_36IN_DPI_X_OFFSET`。

> 所有屏统一用防撕裂显示链路：PSRAM 中一块 LVGL 整屏缓冲 + DPI 双帧缓冲（各屏 `num_fbs = 2`），旋转一律由 PPA 完成。面板 `lcd_init` 交出的 `panel` 必须是 DPI 面板对象（AXS15260 / GX610 通过 `get_dpi_panel` 取底层句柄，其余厂商驱动原地挂钩，返回的就是 DPI 对象）。

> FL7703（4 寸）与 ST7703（4 寸）同为 720×720，但**面板与触摸芯片都不同，互不通用**，各自一份描述。FL7703 模组的 FT6336U 为定制 I2C 地址 0x48（通用件多为 0x38）；驱动已使用新版 `i2c_master` API。

> JD9365（5 寸 8862A）为 720×1280 RGB565，触摸芯片按 FT6336U 处理。启动时只识别标准地址 0x38 和定制地址 0x48，不会对同总线的 0x34 AXP2101 写寄存器。GPIO26 为 LCD/TP 共享复位：JD9365 驱动最后一次释放复位并等待 120ms 后，面板适配层再等待 200ms，然后才扫描 FT6336U。若仍无 0x38/0x48，优先测量 TP_VDD、TP_RST 并检查触摸排线。

> JD9365TX（5.08 寸 IVO G050PH）为 720×720，并带 Jadard In-Cell 触摸。触摸使用 I2C 地址 `0x68`、400kHz。由于厂家资料同时给出了直接模式与 Backdoor 模式，启动时会依次验证直接模式、`Backdoor-03` 和抓包出现的 `Backdoor-01`，并在首轮无有效 ID 时分别执行 System Soft Reset + Por Init 后重试；只有从 `0x40008076` 读到芯片 ID `0x9084` 的模式才会被后续访问沿用。Backdoor 操作先发送 `F2 AA 55 0F F0 68`，读取发送 `F3 + 32 位大端寄存器地址 + 03/01`，写入发送 `F2 + 32 位大端寄存器地址 + 数据`。驱动从 `0x20000904` 读取固件原生分辨率、从 `0x20000F1C` 读取固件版本，并在 GPIO27 下降沿后读取 `0x20011120` 报点。LCD 与 TP 共用 GPIO26 复位，显示初始化后不再翻转该引脚。厂家 2 Lane 与 4 Lane 代码各有 54 条面板命令；机械比对确认唯一差异是 Page 0 / `0xCC`：2 Lane 为 `0x31`，4 Lane 为 `0x33`，因此不再写入同系列芯片推测的 `0x80` 寄存器。当前 ESP32-P4 主机配置为 2 Lane @ 750Mbps，沿用厂家 HSA/HBP/HFP=20/40/20、VSA/VBP/VFP=2/19/120 和非突发同步脉冲模式，并用可整分频的 40MHz 像素时钟（约 58.1Hz）。所有 `SSD_SEND(0x11, ...)` 严格按厂家格式使用 MIPI Generic Long Write，Sleep Out/Display On 使用 Generic Short Write。由于 ESP32-P4 v1.x 的 DSI bridge 输入/输出共用像素格式字段，当前采用 LVGL、framebuffer 和 DSI 全链路 RGB565，避免原 RGB565→RGB888 配置造成纯蓝屏；该 RGB565 链路已由 ESP32-P4 v1.3 实机确认显示正常。正常运行默认关闭硬件彩条并显示 `lv_demo_widgets`。Generic Write 通过 ESP-IDF v5.5.4 HAL 实现，升级 IDF 时必须复核私有 DSI bus 对象布局。

> JD9365TX 触摸代码已通过 ESP-IDF v5.5.4 完整编译，但尚未完成本轮硬件烧录验证。实机验收需要从串口确认芯片 ID `0x9084`、原生分辨率、固件版本原始字节及坐标方向；当前 LVGL 指针只使用第一触点，避免在厂家资料未给出完整多点记录步长时误解析后续触点。

> JD9365（10.1 寸）本批次无触摸，`touch_attach` 为 NULL，不初始化 TP 引脚。该屏扫描方向与 LVGL 坐标相反，面板初始化后在 `jd9365_10_1in_lcd.c` 里显式 `esp_lcd_panel_mirror(true, true)`；背光改用本工程统一的 GPIO 开关（范例原本占用 LEDC 做 PWM 调光）。

> JD9366（10.1 寸）移植自 `E:\ESP32P4\ESP32P4-10.1IN-JD9366` 的 `main` 分支，保留供应商 1000Mbps Lane、80MHz DPI 与 800×1280 时序。触摸使用 GPIO28/29 和 I2C1，给 GPIO7/8 上的 I2C0 陀螺仪保留独立控制器；LCD/TP 共用 GPIO26 复位，触摸驱动不会再次翻转该引脚。

> FL7707N（9.2 寸 AV092K5U-N10 长条屏）为 462×1920 IPS、反扫、无触摸，复用 `esp_lcd_fl7703` 组件。三处厂家资料陷阱：① `0xBA` 首字节厂家默认 `0x33`（4 lane），P4 硬件只有 2 lane，必须改 `0x31`；② `0xEA` 的长度字段 `0x40` 与正文不符，按实际列出的 61 个参数发送；③ `0xCC` 保持反扫 `0x07`——实测单改正扫 `0x0B` 显示异常，GIP 表与扫描方向必须成套换。60Hz 需要 84.672MHz 像素时钟，不是 DPI 时钟源整数分频，取 80MHz（240/3）后约 56.7Hz；htotal 720 / vtotal 1960。

> JD9365DA-H3 系列（3.4 寸 BOE QV034LDQ-N80 800×800、4 寸 BOE QV040LDQ-N80 720×720）均为 GT911 触摸，复用 `esp_lcd_jd9365` 组件（同家族，只换初始化表与时序）。两份厂家初始化表逐字比对，唯一实质差异是页 1 的 `0x40`（RSO 分辨率：800 宽为 `0x00`，720 宽为 `0x04`）——同一颗驱动 IC 配不同玻璃。厂家 0x80=0x01 本就是 2 lane，无需像其他 JD9365 系列那样改 lane 字节。时序沿用 5 寸 8862A 的教训：保住面板标称行时间 19.84µs，DPI 取 48MHz（240/5 整数分频）后把多出的 72px 全加进 HFP（40→112），htotal 952 / vtotal 840 ≈ 60.0Hz。厂家 PLL_CLOCK=177（354Mbps/lane）恰为 16bpp 带宽下限，主机取 750Mbps。初始化表 197 条由脚本转换自厂家 MTK LCM 文件，未手抄。

> JD9365TN（9.3 寸天马 TM093XYKS01-00）为 600×1600 长条屏，带 JD9365TN In-Cell 触摸（见下文）。命令通道与 JD9365TX 同族（0xDF 解锁 90 69 F9、0xDE 翻页、整段 Generic Write——厂家 SSD2828 配置寄存器 B7=0x0159 的 DCS 位为 0），所以不能套 `esp_lcd_jd9365` 组件（那颗是 0xE0 翻页 + 0x80 设 lane），`jd9365tn_9_3in_lcd.c` 自己建 DPI 面板、经 DSI HAL 下发 48 条厂家序列（脚本转换，未手抄）。厂家原文两处必改：① `0xCC` 由 `0x33`(4 Lane) 改 `0x31`(2 Lane)，与 JD9365TX 同解；② `0xCF` 的长度字段写 `0x2E`(45 个参数) 但正文实际列了 51 个（多出的是 CGO_TCH_LV_KEEP_L/R 与 CGO_VBLK_SEL），按实际参数发送，与 FL7707N 的 `0xEA` 处理一致。时序沿用 JD9365DA 的做法保住面板标称行时间 9.137µs：厂家 htotal 680 @74.4192MHz，P4 取 80MHz（240/3）后把多出的 51px 全加进 HFP（20→71），htotal 731 / vtotal 1824 ≈ 60.0Hz。2026-10-19 在 ESP32-P4 v3.2 板卡（高信 GX093-I4018E30A-05 模组）实机验证显示正常，RGB565 与默认 LP 设置即可；若换板后出现行相位错位或画面水平回卷，先试 `dpi_config.flags.disable_lp = true`（GX610 与 JD9365TX 都靠这一项对齐厂家的连续 HS 视频模式）。
>
> **JD9365TN 触摸**：JD9365TN 为 TDDI，数据手册只给出 I2C 地址 0x68 与 TCH_ATTN 低有效，没有寄存器表（模组规格书 FPC 也未列触摸脚，实测走 AIbox 的 IO28/29、INT=IO27）。实现按同族 JD9365TX（本仓库）与 JD9366T（厂家 Linux 驱动）归纳：硬件寄存器走 BackDoor（`F2 AA 55 0F F0 68` 进入、`F3`+地址+`03` 读、`F2 AA 88 00 00 00` 退出），启动时在 ERAM 基址 `0x20011000`/`0x20021000` × 三种 SRAM 读法中探测 section 就绪标志 `0xA55A`，再从 section 表取报点地址/长度与触摸分辨率，表项异常时退回「基址+0x120、60 字节」。2026-10-19 实测：芯片 ID `0x9069`，BackDoor-03 命中基址 `0x20011000`，报点 `0x20011120`/60 字节，固件分辨率 600×1600、通道 18×32，约 17ms 一帧，用户确认竖屏与横屏方向正确。本屏建 DSI 总线时改为 `phy_clk_src = 0`，P4 v3 上不再 abort；Generic Write 依赖的 `esp_lcd_dsi_bus_t` 私有前缀已在 IDF v5.5.5 核对。

> JD9366TC（10.25 寸 INX A325）为 720×1920 长条屏，3 Power，带 JD9366T In-Cell 触摸（见下文）。复用 `components/esp_lcd_jd9366` 组件；传入本屏外部初始化表时，组件按顺序原样下发，不使用组件默认表。原始厂家 102 条序列来自《JD9366TC_Single_INX10.25(A325)_720x1920_3 power_wi TESN_Long V_Gamma2.0_20251107》：`SSD_SEND(0x00,…)` 为单参数写、`SSD_SEND(0x01,…)` 为多参数写、`DCS_Short_Write_NP` 为无参数写。
>
> **2 Lane 初始化已按厂家补充截图修改（2026-09-08）**：`0x30=0x08` 切到 Page 0x08 后，在 `0x5C=0x72` 与 `0x62=0x00` 之间依次加入 `0x5D=0x0D`、`0x5F=0x01`，共 104 条初始化命令。截图明确注明 `0x5F` 的 `0x01=2 Lane`、`0x02=3 Lane`；ESP32-P4 主机使用 2 Lane。截图文件名为 `5418bbb3b140f4d088d990f7b79c5297.png`，由用户提供。
>
> 当前点屏配置为 **RGB888、2 Lane @ 1000Mbps、80MHz DPI**，HSA/HBP/HFP=`8/28/40`，VSA/VBP/VFP=`8/20/180`，总时序 `796×2128`，计算刷新率约 **47.23Hz**。采用突发模式（`JD9366TC_NON_BURST=0`），消隐期禁止进入 LP（`JD9366TC_DISABLE_LP=1`）。当前 RGB888 的像素流按 `80MHz×24bit/2 Lane` 计算为每 Lane 960Mbps；保留 80MHz，不启用原有 120MHz 条件分支。厂家模组规格书第 14 页 UI 最小 1ns，对应每 Lane 上限 1000Mbps。
>
> 当前默认 `JD9366TC_TEST_PATTERN=0`，通过 `MIPI_DSI_PATTERN_NONE` 关闭硬件彩条并启用 DSI bridge 的 framebuffer 输出，启动 LVGL 9.5.0 的 `lv_demo_widgets`。显示层使用 RGB888、720×1920 竖屏、显示走统一的防撕裂链路（`lcd_display.c`：PSRAM 整屏 DIRECT 渲染 + PPA 整帧写 DPI 后台帧缓冲）；全局 `CONFIG_LV_COLOR_DEPTH=16` 保持不变，构建配置已启用 RGB888 软件绘制支持。BOOT 键 GPIO35 可切换横竖屏。默认 `JD9366TC_ENABLE_DSI_READBACK=0`，视频启动后不发送面板回读命令，仅通过 MMIO 记录主机状态，排除模式切换对 framebuffer 连续输出的影响；若手动启用回读，保留原有视频模式恢复逻辑。
>
> **2026-09-08 用户已确认 LVGL 实物画面正常**：采用关闭面板回读与硬件彩条的版本，通过 COM107 烧录至 ESP32-P4 v1.3（MAC `80:f1:b2:d1:33:ee`），各分段写入校验通过。该实机固件 ELF SHA256 前缀为 `1fbaf5ce0`，本地启动日志 `build/jd9366tc_lvgl_no_readback_boot_20260908_121225.log` 确认 `lv_demo_widgets` 已加载、RGB888 双缓冲生效；`CMD_MODE=0`、`LPCLK=0x03`，主机颜色编码 `0x05`，`INT0/INT1` 快照均为 0。15 秒日志采集期间未发现崩溃，并记录到 BOOT 键切换横屏事件；旋转画面效果尚未单独确认。
>
> **触摸**：JD9366T In-Cell（16×45 通道）走面板 6Pin 触摸座的 I2C（IO28/29，INT=IO27，TP_RESET 与 LCD 共用 IO26），按厂家 `jdchipset_JD0366TC_RK_IIC_01.C9` Linux 驱动移植：地址 0x68，BackDoor 访问（每次读写前写 `F2 AA 55 0F F0 68` 进入、结束写 `F2 AA 88 00 00 00` 退出，读为 `F3`+32 位大端地址+`03` 后 repeated start 读回）。启动时读芯片 ID（`0x40008076`，期望 `0x9032`），等 ERAM `0x20021000` 就绪标志 `0xA55A`，再从 section 表取坐标报点地址/长度与触摸分辨率，不写死；未就绪时按厂家流程软复位触摸 SoC（不翻共享复位脚）。INT 下降沿读报点，`[3]` 起每指 5 字节、X/Y 大端 16 位，越界或 `0xFFFF` 为无效点。未复用 `components/esp_lcd_touch_jd9366`（10.1 寸用，读报点不带 BackDoor 命令且坐标为分区插值，与厂家协议不符）。
>
> 2026-10-19 在 ESP32-P4 v3.2 板卡（COM191）实机验证：芯片 ID `0x9032`，固件分辨率 720×1920（与显示一致，无需缩放/交换），报点地址 `0x20021120`、长度 60 字节，约 21ms 一帧；用户确认竖屏与横屏触摸方向正确。本屏建 DSI 总线时同样改为 `phy_clk_src = 0`，P4 v3 上不再 abort。
>
> **12.3 寸（高信 GX123-40MB-A1+INCELL）**：规格书驱动 IC 同为 JD9366TC，720×1920、前后肩时序（HSA/HBP/HFP=8/28/40、VSA/VBP/VFP=8/20/180）与 In-Cell 触摸均与 10.25 寸相同，因此在同一驱动文件中新增 `lcd_panel_jd9366tc_12_3in`，共用 DSI/DPI、RGB888、P4 v3 时钟修复与触摸代码，只换初始化表。厂家《12.3_JD9366_MIPI4L_260623》96 条由脚本转换（剔除 BIST 注释块），原文为 4 Lane，按文末注释在原位置启用 2 Lane（Page 08：`0x5D=0x0D`、`0x5F=0x01`），共 99 条；厂家要求 `0x11` 后等 800ms。厂家 PCLK 85MHz（约 50Hz）P4 无法整数分频，沿用 80MHz（约 47Hz）。2026-10-19 在 ESP32-P4 v3.2 板卡实机验证：用户确认显示正常；触摸芯片 ID `0x9032`，固件分辨率 720×1920、通道 16×48，报点 `0x20021120`/60 字节。

> FL51277（10.2 寸高信 GX1011S20217-TDDI，IVO G102CH）为 440×1920 长条屏，2-lane / 1000Mbps，DPI 80MHz（≈60.0Hz），LVGL 与 DPI 均 RGB888。数据手册的 MIPI 视频数据类型只有 0x3E（24 位 RGB888），所以不能走 RGB565。初始化序列 26 条由脚本从厂家 `FL51277_IVO10.2_G102CH_IPS_Code_PIC_正掃_60Hz_V1.0_20260730-gamma2.2` 转换，改动两处：`0xA4` 由 `0x33`(4 Lane) 改 `0x31`(2 Lane)；`0x11` 退出睡眠后重新解锁并补写一次 `0xA4=0x31` 再 `0x29`（同族 FL7707-G5 实测退出睡眠会重载 OTP 默认 4 Lane）。厂家时序 HSA/HBP/HFP=20/40/40、VSA/VBP/VFP=4/12/273（规格书 vtotal 写 2009 为笔误，实际 2209）；71MHz 不是 240MHz 的整数分频，取 80MHz 后**行时序必须保持厂家 htotal 540**，改由 VFP 补到 533（vtotal 2469）得 60Hz：曾按其他屏的做法把 HFP 补到 104 保住行时间，2026-10-19 实测 FFFFFF～F0F0F0 高灰阶出现固定黑色竖线（E0E0E0 以下正常，帧缓冲数据逐行逐列核对无误，调 Vop/VCOM 无效），恢复 HFP 40 后消失；VFP 保持 273 时为 67Hz，底部残留一条线。TDDI 触摸走独立 6Pin 座的 I2C（IO28/29，INT=IO27，复位与 LCD 共用 IO26），按厂家 `ST_TDDI_TPDriver_v45.00` Linux 驱动移植：地址 0x55、16 位大端寄存器，先写地址并 STOP、隔 50µs 再读；固件在 IC 内置 Flash，主机无需下载。INT 下降沿唤醒任务，从 0x10 读 `max_touches×7+5` 字节并按厂家算法校验。实测触摸固件修订 1.50.1.7、芯片 ID 0x86、分辨率 440×1920（与显示一致，不需缩放）、最多 5 点。LVGL 指针设备只取首点。
>
> 2026-10-19 在 ESP32-P4 v3.2 板卡上实机验证显示与触摸正常（p4c5 仓库，IDF v5.5.5）；移植到本分支后按 IDF 6.1 构建，显示走统一的防撕裂链路（`lcd_display.c`），尚未在 6.1 固件上复测。

> 像素格式依据：实测 `0x0C=0x70`，DPI 字段 `[6:4]=7` 对应 RGB888，而旧主机颜色编码为 `0x00`（RGB565），两端格式不一致。模组规格书第 4 页也注明 8-bit 色深、16.7M 色。因此将 LVGL、framebuffer、DPI 输入/输出统一为 RGB888，并在初始化结构体中直接设置输入/输出格式。Page 0x08 回读 `0x5D=0x0D`、`0x5F=0x01`，确认厂家 Lane 配置已写入；访问后恢复 Page 0。

> 回读限制与黑屏修复依据：ESP-IDF v5.5.4 的 `components/hal/mipi_dsi_hal.c` 中，`mipi_dsi_hal_host_gen_read_short_packet()` 会关闭视频模式，返回时不恢复。初始化后回读会把主机留在命令模式，阻断视频和硬件彩条。诊断分支保存并恢复 `MODE_CFG.CMD_VIDEO_MODE`，实机日志确认 `读取前=0，读取后=1，恢复后=0`，但仅恢复模式时 LVGL 仍只有背光；默认关闭整个面板回读流程后，用户确认 LVGL 显示正常。因此正常运行必须保持回读关闭，不能把模式寄存器恢复视为 framebuffer 连续输出的充分保证。诊断分支依赖 P4 私有寄存器，升级 IDF 后需复核 HAL 行为。

## BOOT 键横竖屏切换

`main/rotate_key.c`（GPIO35）：按一次在横竖屏间切换，面板无关，所有屏生效。按物理长宽判定方向（物理竖屏时 0° 为竖、90° 为横），初始方向沿用面板描述的 `init_rotation`。中断只发通知，消抖与 LVGL 操作在任务里做（`lvgl_port_lock` 内），长按不连续翻转。**只在 0°/90° 之间切**：180°/270° 依赖 PPA 整块翻转，而 `esp_lvgl_port` 在 PPA 失败时会静默回退未旋转原图，表现为"设了却没反应"。

## 桌面钢琴（条形屏）

`main/lvgl_demo.h` 的 `LVGL_APP_PIANO` 开关：为 GX610 12 寸 1920×140 横屏设计的钢琴 UI（`ui_piano.c`，纯 LVGL、按逻辑分辨率自适应，换屏也能用），发声走 `piano_audio.c`：ES8389 codec + I2S + 内置加法合成器，纯实时合成无采样文件，依赖 `espressif/esp_codec_dev`（必须开 `CODEC_I2C_BACKWARD_COMPATIBLE`，否则新版 i2c_master 与触摸的 legacy i2c 驱动冲突）。多点触摸事件经 `touch_listener` 直通钢琴 UI，支持和弦。

## 条形屏展示界面（12 寸无触摸）

模组不带 TW3118 触摸时，把 `LCD_PANEL_ACTIVE` 指向 `lcd_panel_gx610_12in_notouch`。它与 `lcd_panel_gx610_12in` 共用同一套面板初始化、DSI 时序和显示参数（140×1920 RGB565，旋转 90° 为 1920×140 横屏），区别只有：

- 共享复位释放后不探测触摸 I2C，不创建 LVGL 输入设备，也不注册多点直连；
- `LVGL_APP_PIANO` 自动为 0，`LVGL_APP_STRIP` 自动为 1，加载 `main/ui_strip.c`：屏信息 + 运行时长、实时曲线、频谱柱、滚动字幕、加载转圈，全部由 `lv_timer` 自动驱动，不需要任何输入。BOOT 键切到竖屏（140×1920）时卡片自动改为纵向排列。

屏上文字为英文：当前 LVGL 只启用了 Montserrat 字库，不含中文字形。客户界面需要中文时，需要另外启用 CJK 字库或生成自定义字库。客户自己的界面可以直接替换 `lvgl_demo.c` 中 `ui_strip_create()` 的调用。

## 构建与烧录

```powershell
$env:IDF_TOOLS_PATH = 'C:\Espressif'
$env:IDF_PYTHON_ENV_PATH = 'C:\Espressif\python_env\idf6.1_py3.13_env'
$env:IDF_COMPONENT_STORAGE_URL = 'https://components-file.espressif.cn'
cmd /c "call `"C:\Espressif\frameworks\esp-idf-v6.1\export.bat`" && idf.py -p <串口> flash monitor"
```

### 主控为 ESP32-P4X（ESP32-P4 芯片 v3.x）

当前板子是 ESP32-P4X（芯片版本 v3.x，需 ESP-IDF ≥ v5.5.3），`sdkconfig.defaults` 已改为
`CONFIG_ESP32P4_SELECTS_REV_LESS_V3=n`、`CONFIG_ESP32P4_REV_MIN_300=y`、`CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400=y`；
v3.x 与 v1.x 固件互不兼容，旧 v1.x 板改回 `=y / REV_MIN_100 / 360 MHz`。

**P4X 上 DSI 总线创建会 `abort()` 的坑**：旧宏 `MIPI_DSI_PHY_CLK_SRC_DEFAULT` 固定为 `PLL_F20M`，
而 v3.x 的 DSI PHY PLL 参考源只剩 XTAL/APLL/CPLL/SPLL/MPLL，LL 层碰到 PLL_F20M 直接 abort
（`esp_lcd_new_dsi_bus → _mipi_dsi_ll_set_phy_pllref_clock_source`）。全部 16 块屏的
`esp_lcd_dsi_bus_config_t.phy_clk_src` 已改为 `0`，由驱动按编译目标芯片版本自动选
（v1.x → PLL_F20M，v3.x → XTAL）。各屏在 P4X 上的点亮效果仍需逐块实机验证。

### ESP-IDF 6.1 迁移要点

本分支 `sdkconfig` 已按 ESP-IDF 6.1.0 生成，以 6.1 构建；代码保持对 5.5.3+ 的源码兼容，但 5.x 未再验证。

- DPI 配置去掉 `pixel_format` 与 `flags.use_dma2d`，统一改用 `in_color_format` / `out_color_format`（5.5 中 `in_color_format` 会覆盖 `pixel_format`，同一写法两版通用）；组件宏的参数改为 `LCD_COLOR_FMT_RGB565/888`。
- `esp_lcd_panel_dev_config_t.color_space` 在 6.x 删除，本地 jd9365 / jd9366 / fl7703 驱动改读 `rgb_ele_order`（5.5 中二者是同一 union）。
- `driver` 组件在 6.x 不再传递 GPIO / I2C master / PPA，各组件 CMake 改为显式依赖 `esp_driver_gpio` / `esp_driver_i2c` / `esp_driver_ppa`。
- DPI 帧完成回调 6.x 名为 `on_frame_buf_complete`（5.x 为 `on_refresh_done`，6.x 中两者是同一 union 成员），`lcd_display.c` 按版本选择。
- 托管组件版本在 `main/idf_component.yml` 中锁定（`dependencies.lock` 不入库）。

## 关键配置（血泪坑，缺一不显示）

`sdkconfig.defaults` 里这几项是 6.2 屏能正常点亮的**必要条件**——移植等价的驱动代码却花屏/崩溃/白屏，根因几乎都在配置而非驱动：

- **`CONFIG_IDF_EXPERIMENTAL_FEATURES=y`** —— **花屏根因**。P4 上它关系到 200MHz PSRAM / MSPI 时序；本工程代码 XIP on PSRAM，缺此项时高速 PSRAM 时序偏差会悄悄损坏 framebuffer/DSI 配置 → 花屏但不崩溃。
- **`CONFIG_ESP_TASK_WDT_EN=n`** —— 大屏（1280×452）+ 软件旋转的首屏渲染占住 CPU 超过默认 5s 看门狗超时，否则 IDLE 饿死 panic。
- **`CONFIG_FREERTOS_HZ=1000`**、`CONFIG_FREERTOS_TIMER_TASK_STACK_DEPTH=4096` —— 与已验证范例对齐。
- **PSRAM**：`SPIRAM_MODE_HEX` + `SPEED_200M` + `XIP_FROM_PSRAM`；**Cache**：256KB / 128B line；`COMPILER_OPTIMIZATION_PERF`。
- **LVGL**：原生色深 16 位，各屏在显示设备层显式指定 RGB565/RGB888；`LV_USE_DEMO_WIDGETS`。
- **PPA / 基准测试**：`LVGL_PORT_ENABLE_PPA`、`LV_USE_DEMO_BENCHMARK`、`LV_USE_SYSMON` + `LV_USE_PERF_MONITOR`，见下文两节。

> ⚠️ **改 `sdkconfig.defaults` 不会影响已存在的 `sdkconfig`**——IDF 只在首次生成时读取默认值。改完必须确认目标项在 `sdkconfig` 里的实际取值（`grep CONFIG_XXX sdkconfig`），否则就是空改：构建照样通过，配置一项没生效。本工程 `sdkconfig` 已入库，两个文件都要同步改。

### 代码侧三个必备约束

- **LVGL 任务栈 ≥ 16KB**（`lvgl_start` 里 `port_cfg.task_stack = pd->task_stack`）：`lv_demo_widgets` 的图表画坐标轴标签走 newlib 浮点 printf 吃栈，默认 7168 会栈溢出。
- **所有 LVGL API 必须在 `lvgl_port_lock()` 内调用**（`set_rotation` / indev 创建 / `lv_demo_widgets`）：否则与 esp_lvgl_port 渲染任务竞态，命中 `lv_inv_area` 的 `rendering_in_progress` 断言 → 死锁（白屏 / 看门狗）。
- **不要自己调 `lv_init()`**：`esp_lvgl_port` 会在它自己的 `taskLVGL` 里调用，并用任务通知阻塞 `lvgl_port_init()` 直到初始化完成（超时 5s）。抢先调只会让 port 那次变成空操作并打印 `lv_init: already initialized` 警告，还把初始化上下文挪到了 app_main 任务。`lvgl_port_init()` 返回后 LVGL 即已就绪，可直接用。

## 🛡️ 防撕裂显示链路

旧版用 `esp_lvgl_port` 局部刷新（多数屏 `avoid_tearing=false`，横屏再叠 `sw_rotate`）：每个局部区域经 `draw_bitmap` 拷进 DPI **正在扫描**的帧缓冲（IDF 5.5.5 / 6.1 的 `dpi_panel_draw_bitmap` 都写 `fbs[cur_fb_index]`），扫描与改写同时发生，拖动/动画时撕裂。现由 `main/lcd_display.c` 统一处理：

1. LVGL 用 DIRECT 模式渲染到一块逻辑分辨率整屏缓冲（PSRAM），BOOT 键旋转后 LVGL 自动换宽高；
2. 每帧最后一个脏区 flush 时，PPA 按当前旋转把脏区写入 DPI 后台帧缓冲（90° 映射与旧 `esp_lvgl_port` 一致，朝向和触摸不变）。后台缓冲上次写入在两帧之前，所以写「本帧 + 上一帧」脏区并去重合并；合计达到整屏、脏区超过 32 块或旋转刚变化（连续两帧）时整帧写。脏区合并参考 esp32p4c5_aibox 仓库的 `lcd_tearfree.c`；
3. `draw_bitmap` 传帧缓冲自身指针且只给 1 行，驱动只回写这一行 Cache 并切换下一帧扫描地址，不拷贝（帧缓冲只由 PPA 经 DMA 写入，CPU 不写，无需整帧回写）；
4. 被换下的缓冲须再经过 2 次 DPI 帧完成回调才可再写，覆盖提交与 DMA 换址同时发生的竞争，LVGL 任务与 DPI 中断不必同核；等待超过 100ms 打印「显示同步」告警，但不改写扫描中的缓冲；
5. 触摸、按键等其他任务改界面时经 `LV_EVENT_INVALIDATE_AREA` 立即唤醒 LVGL 任务，不必等 `task_max_sleep_ms`（500ms）。

代价与限制：

- **内存**：每屏 3 份整屏缓冲（DPI ×2 + LVGL ×1）全在 PSRAM，最大为 JD9366TC 720×1920 RGB888，约 3×4.1MB；
- **帧率**：上限为面板 DPI 刷新率（见上表）。PPA 搬运量随脏区变化，整屏时最重：p4c5 在 FL51277 440×1920 RGB888 上实测整屏 PPA 约 33ms（受 PSRAM 带宽限制）；局部动画只搬脏区。`LCD_DISPLAY_STATS=1` 每 5 秒打印帧数、写入比例、等待与 PPA 耗时；
- **对齐**：PPA 直写要求帧缓冲大小按 128B（L2 Cache 行）对齐，现有各屏分辨率均满足，新增屏时 `lcd_display_create` 会检查；
- `CONFIG_LVGL_PORT_ENABLE_PPA` 只影响 `esp_lvgl_port` 自己的显示路径，本工程已不使用该路径。

## 📊 基准测试

改 `main/lvgl_demo.h` 的 `LVGL_DEMO_BENCHMARK` 为 `1` 重新编译，即用 `lv_demo_benchmark` 替代 `lv_demo_widgets` 跑固定场景分数。显示链路对所有屏一致，跑分差异主要来自分辨率、色深和面板刷新率；对比时固定同一块屏、同一份 demo。

> `CONFIG_LV_USE_PERF_MONITOR=y` 会在屏幕右下角常驻 FPS/CPU 悬浮层——**跑日常 widgets demo 时也会显示**，不需要就把它和 `LV_USE_SYSMON` 关掉。`CONFIG_LV_USE_DEMO_BENCHMARK=y` 会让固件固定增大约 70KB（当前分区仍余约 71%），不跑基准可关闭。

> 日志默认走 USB-JTAG（删 `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG` 可回到 UART 控制台）。
> ESP-Hosted WiFi 相关代码在 `main`/`p4-hosted-wifi-scan` 分支，本分支已移除。
