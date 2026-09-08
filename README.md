# ESP32-P4 6.2 寸桌搭

AIbox 板（ESP32-P4 + ESP32-C5）上的 6.2 寸 AXS15260 桌面伴侣固件：主页图标轮播、翻页时钟、股票查看器、游戏大厅（2048 / 小恐龙 / 打砖块）、小智 AI 对话、音乐频谱、USB 副屏、Wi-Fi 配网和天气。

应用层从范例工程 `E:\ESP32P4\esp32p4_6.2in_axs15260d`（分支 `codex/lvgl8-port`）移植；屏幕上电、LVGL 接入和触摸挂载仍走本工程原有的**面板描述表**，所以换屏只改 `main/lcd_panel_select.h`。

## 目录结构

| 目录 | 作用 |
| :--- | :--- |
| `main/app/` | 应用框架：板级显示、素材、页面注册/运行时/任务调度、导航按钮 |
| `main/ui/` | 页面 UI：主页、配网、翻页时钟、股票、游戏大厅 |
| `main/games/` | 2048 / Dino Run / Block Breaker |
| `main/features/` | 小智 AI 对话（esp-sr 唤醒 + MQTT）、音乐频谱、USB 副屏 |
| `main/services/` | Wi-Fi 扫描连接、配网信息 NVS、天气、SNTP |
| `main/drivers/` | SD 卡扫描 |
| `main/tusb/` | TinyUSB 描述符与配置（USB 副屏用） |
| `main/*_lcd.c/.h` | 面板描述表（本工程原有的多屏架构，见下文） |
| `main/cmake/*.cmake` | 分组源码清单，`main/CMakeLists.txt` 汇总 |
| `assets/ui/` | ARGB8888 图片素材原图 + `manifest.json` |
| `assets/app_font_dingtalk_20.bin` | 独立烧录到 `app_assets` 分区的字体素材 |
| `tools/gen_static_images.py` | 由 `assets/ui/` 生成 `main/app/generated_assets/app_static_images.c` |

## 启动流程（`main/main.c`）

1. `app_nvs_init()` —— NVS。
2. `app_hosted_wifi_init()` —— **先释放 C5 的 BOOT strap（P4 IO53=1），再 `esp_hosted_init()`**。失败只警告，不挡界面。
3. `board_display_init()` —— 面板描述表上电 → PWM 接管背光并熄灭 → `esp_lvgl_port` 接入显示 → 挂触摸。
4. 建 UI（素材、主页、事件），`lv_refr_now()` 刷出首帧。
5. 首帧完成后才 `board_display_backlight_set(100)` 点亮背光，避免开机白屏。

## Wi-Fi：P4 host + C5 从片（ESP-Hosted）

引脚与配置和本仓库 `main` 分支（实测跑通的扫描固件）一致：SDIO `CMD=19 CLK=18 D0=14 D1=15 D2=16 D3=17`，C5 复位 `IO54`，40MHz 4-bit。

⚠️ **本板 C5 的下载 Strap（C5 GPIO28）由 P4 IO53 控制，必须在 hosted 复位从片之前拉高**，否则 C5 停在下载模式、Wi-Fi 直接不通。因此：

- 根 `CMakeLists.txt` 移除了 `esp_hosted` 的自动构造入口 `port_esp_hosted_host_init.c`（它会在 `app_main` 之前抢先初始化传输层）；
- 改由 `main/app/app_init.c` 的 `app_hosted_wifi_init()` 先拉高 IO53，再显式 `esp_hosted_init()`。

C5 空片请先经 U14 排针用 UART 烧录 ESP-Hosted-MCU Slave 2.12.9 的 `network_adapter`，本分支不带 SDIO 首刷。

## 音频：ES8389（与范例工程不同）

范例板是 **ES8311（出）+ ES7210 四麦阵列（入，TDM 4 slot）**；AIbox 板是**单颗 ES8389 双工**。已按本板重新接线：

| 信号 | P4 GPIO | 说明 |
| :--- | :--- | :--- |
| I2S BCLK / WS | IO12 / IO10 | P4 出时钟，codec 作从机 |
| I2S DOUT / DIN | IO9 / IO11 | DOUT→功放，DIN←麦克风 |
| I2S MCLK | **未连线** | codec 从 BCLK/LRCK 派生，`use_mclk=false` |
| codec I2C SDA / SCL | IO7 / IO8 | I2C1，ES8389 地址 `0x20` |
| PA_CTRL | **IO31** | 高有效，由应用在 codec open 成功后拉高 |

> ⚠️ 范例把功放使能放在 **GPIO53**，而本板 GPIO53 是 C5 的 BOOT 释放脚。直接照搬会同时毁掉声音和 Wi-Fi，已改为 IO31。

其余同步改动：I2S 收发都用 STD 立体声（不再是 TDM 四 slot）；采样率 24k → **16k**（本板无 MCLK 时实测通过的速率）；输入固定取 ch0 麦克风（ch1 是 DAC 回采参考，"取最响通道"会在播放时把 TTS 当成输入导致自唤醒）；单声道解码结果在写入前复制成左右声道。

## 分区与素材（16MB Flash）

| 分区 | 偏移 | 大小 | 内容 |
| :--- | :--- | :--- | :--- |
| `nvs` | 0x9000 | 24K | 配网信息、自选股 |
| `otadata` | 0xf000 | 8K | |
| `phy_init` | 0x11000 | 4K | |
| `model` | 0x12000 | 952K | esp-sr 唤醒词模型（`CONFIG_MODEL_IN_FLASH=y`） |
| `ota_0` | 0x100000 | 13M | 应用（约 10MB，内嵌图片和中文字体） |
| `app_assets` | 0xE00000 | 2M | 字体素材 SPIFFS，运行时挂在 `/app_assets` |

图片素材以 ARGB8888 C 数组编译进固件（约 4.8MB）。改图流程：换掉 `assets/ui/*.raw` 与 `manifest.json`，再跑

```bash
python tools/gen_static_images.py
```

## 从范例工程移植时改了什么

| 项 | 范例工程 | 本分支 |
| :--- | :--- | :--- |
| LVGL | 8.4（`lvgl8_compat.h` 把 LVGL9 命名映射回 8） | **9.5**，兼容层整体被 `#if` 关掉，等于空操作 |
| 图片素材 | LVGL8 `TRUE_COLOR_ALPHA`（RGB565+A，3B/px） | **ARGB8888**（4B/px），从范例仓库 `e137e72^` 取回原始素材重新生成，无 565 round-trip 损失 |
| 显示接入 | `board_display.c` 里写死 DSI 建总线 + 面板初始化 | 走本工程面板描述表，`board_display.c` 只做背光 / 直刷锁 / 性能统计 |
| 屏幕引脚 | RST=24 BL=29 TP=26·27·28·25 | AIbox：RST=26 BL=30 TP=28·29·27（TP 复位与 LCD 共用） |
| Wi-Fi 从片 | ESP32-C6 | **ESP32-C5**，且需先释放 IO53 |
| 音频 | ES8311 + ES7210 | **ES8389**（见上） |
| 背光 | 自己 LEDC，初始化即为 0 | 面板描述表初始化末尾会点亮，`board_display` 随后立刻用 LEDC 接管并熄灭 |

未移植：`components/eezui`（53MB 生成代码，范例固件已不再链接它）。

## 未上板验证的部分

代码已编译通过（`p4_6_2in_desk_setup.bin` 约 10MB，ota_0 余量 23%），但**尚未在实机上跑过**。风险最高的三处：

1. **音频链路**——ES8389 的接线、采样率和声道数按本板 `xiaozhi-p4c5` 分支的实现对齐，但小智对话/频谱页在本分支未实测。
2. **LVGL 8→9 的视觉差异**——范例在 LVGL8 上做过 20 多个"对齐"修复（翻页时钟卡片尺寸/动画节奏、主页图标位置等），这些是针对 LVGL8 渲染差异调的，在 LVGL9 上可能需要重调。
3. **Wi-Fi**——依赖 C5 已烧录 `network_adapter`。

## 面板层：多屏描述表（本工程原有架构）

⚠️ 本分支是单一产品固件，**不编译**多屏 demo 相关文件：`lvgl_demo.c` / `ui_piano.c` / `piano_audio.c` / `rotate_key.c` / `touch_raw_test.c`（它们由 demo 版 `main.c` 驱动，会和 `board_display.c` 抢 `lvgl_port_init`）。文件仍保留在树里，见 `main/cmake/panel_sources.cmake`。以下架构说明沿用自 `mipi_lcd` 分支。

## 架构：面板描述表

一块屏 = 一份 `lcd_panel_desc_t`（见 `main/lcd_panel.h`）：把显示接入参数（分辨率 / 色彩格式 / 缓冲 / 旋转 / 任务栈）+ 面板初始化函数 + 触摸挂载函数打包成一个结构体。每块屏在自己的 `.c` 里填一份并导出，通用代码只认这个结构体，**没有分散的 `#if`**。

| 文件 | 作用 |
| :--- | :--- |
| `main/lcd_panel.h` | 面板抽象 `lcd_panel_desc_t` + 各屏 `extern` 声明 |
| `main/st7703_4in_lcd.c/.h` | 4 寸 ST7703 面板初始化 + GT911 触摸，填 `lcd_panel_st7703_4in` |
| `main/axs15260_6_2in_lcd.c/.h` | 6.2 寸 AXS15260 面板初始化 + 内置触摸，填 `lcd_panel_axs15260_6_2in` |
| `main/st7701_2_76in_lcd.c/.h` | 2.76 寸 ST7701 面板初始化 + CST826 触摸，填 `lcd_panel_st7701_2_76in` |
| `main/st7701_2_1in_lcd.c/.h` | 2.1 寸 ST7701 面板初始化（无触摸），填 `lcd_panel_st7701_2_1in` |
| `main/gx610_12in_lcd.c/.h` | 12 寸 GX610 面板初始化 + TW31xx 触摸，填 `lcd_panel_gx610_12in` |
| `main/jd9366_10_1in_lcd.c/.h` | 10.1 寸 JD9366 面板初始化 + JD9366T BackDoor 触摸，填 `lcd_panel_jd9366_10_1in` |
| `main/jd9365_10_1in_lcd.c/.h` | 10.1 寸 JD9365 面板初始化（无触摸），填 `lcd_panel_jd9365_10_1in` |
| `main/jd9365_5in_lcd.c/.h` | 5 寸 JD9365 8862A 面板初始化 + FT6336U 触摸，填 `lcd_panel_jd9365_5in` |
| `main/jd9365tx_5_08in_lcd.c/.h` | 5.08 寸 IVO G050PH + JD9365TX 面板初始化及 Jadard In-Cell 触摸（2 Lane 主机适配），填 `lcd_panel_jd9365tx_5_08in` |
| `main/fl7703_4in_lcd.c/.h` | 4 寸 FL7703 面板初始化 + FT6336U 触摸，填 `lcd_panel_fl7703_4in` |
| `main/st7703_4in_round_lcd.c/.h` | 4 寸 ST7703 圆屏（8685 模组，无触摸），填 `lcd_panel_st7703_4in_round` |
| `main/fl7707n_9_2in_lcd.c/.h` | 9.2 寸 FL7707N 长条屏 AV092K5U-N10（462×1920，无触摸），填 `lcd_panel_fl7707n_9_2in` |
| `main/jd9365da_3_4in_lcd.c/.h` | 3.4 寸 JD9365DA-H3（BOE QV034LDQ-N80，800×800）+ GT911 触摸，填 `lcd_panel_jd9365da_3_4in` |
| `main/jd9365da_4in_lcd.c/.h` | 4 寸 JD9365DA-H3（BOE QV040LDQ-N80，720×720）+ GT911 触摸，填 `lcd_panel_jd9365da_4in` |
| `main/jd9365tn_9_3in_lcd.c/.h` | 9.3 寸 JD9365TN 长条屏（天马 TM093XYKS01-00，600×1600，无触摸），填 `lcd_panel_jd9365tn_9_3in` |
| `main/jd9366tc_10_25in_lcd.c/.h` | 10.25 寸 JD9366TC 长条屏（INX A325，720×1920，无触摸），填 `lcd_panel_jd9366tc_10_25in` |
| `main/rotate_key.c/.h` | BOOT 键（GPIO35）横竖屏切换，面板无关的通用模块 |
| `main/ui_piano.c/.h` + `main/piano_audio.c/.h` | 条形屏桌面钢琴 UI + ES8389 实时合成发声（`LVGL_APP_PIANO` 开关） |
| `main/lvgl_demo.c/.h` | 通用 `lvgl_start(desc, …)`：按描述表接入 esp_lvgl_port 显示 + 触摸 + `lv_demo_widgets`；仅 `LVGL_DEMO_BENCHMARK`/`LVGL_APP_PIANO` 两个应用级开关，无面板相关 `#if` |
| `main/lcd_panel_select.h` | 用 `#define LCD_PANEL_ACTIVE lcd_panel_xxx` 选当前屏 |
| `main/main.c` | **本分支已换成桌搭应用入口**；demo 版的「配 6 个信号 → `pd->lcd_init` → `lvgl_start`」流程见 `mipi_lcd` 分支 |

### 换屏 / 加新屏

- **换屏**：改 `main/lcd_panel_select.h` 里 `LCD_PANEL_ACTIVE` 指向 `lcd_panel_st7703_4in` / `lcd_panel_axs15260_6_2in` / `lcd_panel_st7701_2_76in` / `lcd_panel_st7701_2_1in` / `lcd_panel_gx610_12in` / `lcd_panel_jd9366_10_1in` / `lcd_panel_jd9365_10_1in` / `lcd_panel_jd9365_5in` / `lcd_panel_jd9365tx_5_08in` / `lcd_panel_fl7703_4in` / `lcd_panel_st7703_4in_round` / `lcd_panel_fl7707n_9_2in` / `lcd_panel_jd9365da_3_4in` / `lcd_panel_jd9365da_4in` / `lcd_panel_jd9365tn_9_3in` / `lcd_panel_jd9366tc_10_25in`，重新编译。
- **加新屏**：① 写一个 `xxx_lcd.c`（实现 `lcd_init`/`touch_attach`，填一份 `lcd_panel_desc_t`）；② 在 `main/lcd_panel.h` 加一行 `extern`；③ 在 `lcd_panel_select.h` 指向它。**其他文件一律不动。**

依赖：`waveshare/esp_lcd_st7703`、本地 `components/esp_lcd_axs15260`、本地 `components/esp_lcd_gx610`、本地 `components/esp_lcd_jd9366` + `components/esp_lcd_touch_jd9366`、本地 `components/esp_lcd_jd9365`、本地 `components/esp_lcd_fl7703` + `components/esp_lcd_touch_ft6336u`、`lvgl/lvgl 9.5.0`、`espressif/esp_lvgl_port ~2.7`、`espressif/esp_codec_dev ~1.5`（钢琴发声）和各屏触摸组件。FL7707N（9.2 寸）复用 `components/esp_lcd_fl7703` 组件（同族命令通道，只换初始化表与时序）。LVGL 由 `esp_lvgl_port` 后台任务驱动。

## 屏幕引脚（本板 AIbox，各屏共用）

> 本分支这 6 个引脚定义在 `main/app/board_display.c`（`mipi_lcd` 分支在 `main/main.c`）。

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

| | ST7703（4 寸） | ST7703 圆屏（4 寸） | AXS15260（6.2 寸） | GX610（12 寸） | JD9366（10.1 寸） | JD9365（10.1 寸） | FL7703（4 寸） | JD9365TX（5.08 寸） | FL7707N（9.2 寸） | JD9365DA（3.4 寸） | JD9365DA（4 寸） | JD9365TN（9.3 寸） | JD9366TC（10.25 寸） |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| 分辨率 | 720×720 | 720×720（圆形显示区） | 452×1280（横屏旋转 90° → 1280×452） | 140×1920（横屏旋转 90° → 1920×140） | 800×1280（竖屏） | 800×1280（竖屏） | 720×720 | 720×720 | 462×1920（开机竖屏，BOOT 键切横屏） | 800×800 | 720×720 | 600×1600（开机竖屏，BOOT 键切横屏） | 720×1920（开机竖屏，BOOT 键切横屏） |
| DSI | 2-lane / 480Mbps，DPI 46MHz | 2-lane / 480Mbps，DPI 49MHz | 2-lane / 1000Mbps，DPI 48MHz | 2-lane / 500Mbps，DPI 25.38MHz | 2-lane / 1000Mbps，DPI 80MHz | 2-lane / 1500Mbps，DPI 80MHz | 2-lane / 750Mbps，DPI 50MHz | 2-lane / 750Mbps，DPI 40MHz | 2-lane / 750Mbps，DPI 80MHz（≈56.7Hz） | 2-lane / 750Mbps，DPI 48MHz（≈60.0Hz） | 2-lane / 750Mbps，DPI 40MHz（≈59.8Hz） | 2-lane / 750Mbps，DPI 80MHz（≈60.0Hz） | 2-lane / 1000Mbps，DPI 80MHz（≈47.23Hz） |
| 色彩 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB888 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB888 |
| 触摸 | GT911 | 无 | AXS15260（内置） | TW31xx（内置） | JD9366T（I2C1，地址 0x68） | 无 | FT6336U（地址 0x48） | Jadard In-Cell（I2C0，地址 0x68） | 无 | GT911 | GT911 | 无 | 无 |
| LVGL 缓冲 | 局部缓冲 `h×50`，DMA 缓冲 | 内部 RAM 单局部缓冲 `h×50`，DMA 缓冲 | PSRAM 双局部缓冲（各 ¼ 屏），软件旋转 | PSRAM 双局部缓冲（各 ¼ 屏），软件旋转 | PSRAM 双局部缓冲（各 300 行） | PSRAM 双整屏缓冲，direct mode + 避撕裂 | 内部 RAM 双局部缓冲 `h×50` | 内部 RAM 单局部缓冲 `h×50` | PSRAM 双局部缓冲（各 ¼ 屏），软件旋转 | 内部 RAM 双局部缓冲 `h×50` | 内部 RAM 双局部缓冲 `h×50` | PSRAM 双局部缓冲（各 ¼ 屏），软件旋转 | PSRAM 双局部缓冲（各 ¼ 屏），软件旋转 |

> AXS15260 软件旋转模式下禁止直接用 DPI framebuffer + `avoid_tearing`（行宽变化会越界花屏）；LVGL 接入同时保留 DPI 数据面板与 vendor 控制面板。

> FL7703（4 寸）与 ST7703（4 寸）同为 720×720，但**面板与触摸芯片都不同，互不通用**，各自一份描述。FL7703 模组的 FT6336U 为定制 I2C 地址 0x48（通用件多为 0x38）；驱动已使用新版 `i2c_master` API。

> JD9365（5 寸 8862A）为 720×1280 RGB565，触摸芯片按 FT6336U 处理。启动时只识别标准地址 0x38 和定制地址 0x48，不会对同总线的 0x34 AXP2101 写寄存器。GPIO26 为 LCD/TP 共享复位：JD9365 驱动最后一次释放复位并等待 120ms 后，面板适配层再等待 200ms，然后才扫描 FT6336U。若仍无 0x38/0x48，优先测量 TP_VDD、TP_RST 并检查触摸排线。

> JD9365TX（5.08 寸 IVO G050PH）为 720×720，并带 Jadard In-Cell 触摸。触摸使用 I2C 地址 `0x68`、400kHz。由于厂家资料同时给出了直接模式与 Backdoor 模式，启动时会依次验证直接模式、`Backdoor-03` 和抓包出现的 `Backdoor-01`，并在首轮无有效 ID 时分别执行 System Soft Reset + Por Init 后重试；只有从 `0x40008076` 读到芯片 ID `0x9084` 的模式才会被后续访问沿用。Backdoor 操作先发送 `F2 AA 55 0F F0 68`，读取发送 `F3 + 32 位大端寄存器地址 + 03/01`，写入发送 `F2 + 32 位大端寄存器地址 + 数据`。驱动从 `0x20000904` 读取固件原生分辨率、从 `0x20000F1C` 读取固件版本，并在 GPIO27 下降沿后读取 `0x20011120` 报点。LCD 与 TP 共用 GPIO26 复位，显示初始化后不再翻转该引脚。厂家 2 Lane 与 4 Lane 代码各有 54 条面板命令；机械比对确认唯一差异是 Page 0 / `0xCC`：2 Lane 为 `0x31`，4 Lane 为 `0x33`，因此不再写入同系列芯片推测的 `0x80` 寄存器。当前 ESP32-P4 主机配置为 2 Lane @ 750Mbps，沿用厂家 HSA/HBP/HFP=20/40/20、VSA/VBP/VFP=2/19/120 和非突发同步脉冲模式，并用可整分频的 40MHz 像素时钟（约 58.1Hz）。所有 `SSD_SEND(0x11, ...)` 严格按厂家格式使用 MIPI Generic Long Write，Sleep Out/Display On 使用 Generic Short Write。由于 ESP32-P4 v1.x 的 DSI bridge 输入/输出共用像素格式字段，当前采用 LVGL、framebuffer 和 DSI 全链路 RGB565，避免原 RGB565→RGB888 配置造成纯蓝屏；该 RGB565 链路已由 ESP32-P4 v1.3 实机确认显示正常。正常运行默认关闭硬件彩条并显示 `lv_demo_widgets`。Generic Write 通过 ESP-IDF v5.5.4 HAL 实现，升级 IDF 时必须复核私有 DSI bus 对象布局。

> JD9365TX 触摸代码已通过 ESP-IDF v5.5.4 完整编译，但尚未完成本轮硬件烧录验证。实机验收需要从串口确认芯片 ID `0x9084`、原生分辨率、固件版本原始字节及坐标方向；当前 LVGL 指针只使用第一触点，避免在厂家资料未给出完整多点记录步长时误解析后续触点。

> JD9365（10.1 寸）本批次无触摸，`touch_attach` 为 NULL，不初始化 TP 引脚。该屏扫描方向与 LVGL 坐标相反，面板初始化后在 `jd9365_10_1in_lcd.c` 里显式 `esp_lcd_panel_mirror(true, true)`；背光改用本工程统一的 GPIO 开关（范例原本占用 LEDC 做 PWM 调光）。

> JD9366（10.1 寸）移植自 `E:\ESP32P4\ESP32P4-10.1IN-JD9366` 的 `main` 分支，保留供应商 1000Mbps Lane、80MHz DPI 与 800×1280 时序。触摸使用 GPIO28/29 和 I2C1，给 GPIO7/8 上的 I2C0 陀螺仪保留独立控制器；LCD/TP 共用 GPIO26 复位，触摸驱动不会再次翻转该引脚。

> FL7707N（9.2 寸 AV092K5U-N10 长条屏）为 462×1920 IPS、反扫、无触摸，复用 `esp_lcd_fl7703` 组件。三处厂家资料陷阱：① `0xBA` 首字节厂家默认 `0x33`（4 lane），P4 硬件只有 2 lane，必须改 `0x31`；② `0xEA` 的长度字段 `0x40` 与正文不符，按实际列出的 61 个参数发送；③ `0xCC` 保持反扫 `0x07`——实测单改正扫 `0x0B` 显示异常，GIP 表与扫描方向必须成套换。60Hz 需要 84.672MHz 像素时钟，不是 DPI 时钟源整数分频，取 80MHz（240/3）后约 56.7Hz；htotal 720 / vtotal 1960。

> JD9365DA-H3 系列（3.4 寸 BOE QV034LDQ-N80 800×800、4 寸 BOE QV040LDQ-N80 720×720）均为 GT911 触摸，复用 `esp_lcd_jd9365` 组件（同家族，只换初始化表与时序）。两份厂家初始化表逐字比对，唯一实质差异是页 1 的 `0x40`（RSO 分辨率：800 宽为 `0x00`，720 宽为 `0x04`）——同一颗驱动 IC 配不同玻璃。厂家 0x80=0x01 本就是 2 lane，无需像其他 JD9365 系列那样改 lane 字节。时序沿用 5 寸 8862A 的教训：保住面板标称行时间 19.84µs，DPI 取 48MHz（240/5 整数分频）后把多出的 72px 全加进 HFP（40→112），htotal 952 / vtotal 840 ≈ 60.0Hz。厂家 PLL_CLOCK=177（354Mbps/lane）恰为 16bpp 带宽下限，主机取 750Mbps。初始化表 197 条由脚本转换自厂家 MTK LCM 文件，未手抄。

> JD9365TN（9.3 寸天马 TM093XYKS01-00）为 600×1600 长条屏，本批次无触摸。命令通道与 JD9365TX 同族（0xDF 解锁 90 69 F9、0xDE 翻页、整段 Generic Write——厂家 SSD2828 配置寄存器 B7=0x0159 的 DCS 位为 0），所以不能套 `esp_lcd_jd9365` 组件（那颗是 0xE0 翻页 + 0x80 设 lane），`jd9365tn_9_3in_lcd.c` 自己建 DPI 面板、经 DSI HAL 下发 48 条厂家序列（脚本转换，未手抄）。厂家原文两处必改：① `0xCC` 由 `0x33`(4 Lane) 改 `0x31`(2 Lane)，与 JD9365TX 同解；② `0xCF` 的长度字段写 `0x2E`(45 个参数) 但正文实际列了 51 个（多出的是 CGO_TCH_LV_KEEP_L/R 与 CGO_VBLK_SEL），按实际参数发送，与 FL7707N 的 `0xEA` 处理一致。时序沿用 JD9365DA 的做法保住面板标称行时间 9.137µs：厂家 htotal 680 @74.4192MHz，P4 取 80MHz（240/3）后把多出的 51px 全加进 HFP（20→71），htotal 731 / vtotal 1824 ≈ 60.0Hz。**未经实机验证**；若出现行相位错位或画面水平回卷，先试 `dpi_config.flags.disable_lp = true`（GX610 与 JD9365TX 都靠这一项对齐厂家的连续 HS 视频模式）。

> JD9366TC（10.25 寸 INX A325）为 720×1920 长条屏，3 Power，本批次无触摸。复用 `components/esp_lcd_jd9366` 组件；传入本屏外部初始化表时，组件按顺序原样下发，不使用组件默认表。原始厂家 102 条序列来自《JD9366TC_Single_INX10.25(A325)_720x1920_3 power_wi TESN_Long V_Gamma2.0_20251107》：`SSD_SEND(0x00,…)` 为单参数写、`SSD_SEND(0x01,…)` 为多参数写、`DCS_Short_Write_NP` 为无参数写。
>
> **2 Lane 初始化已按厂家补充截图修改（2026-09-08）**：`0x30=0x08` 切到 Page 0x08 后，在 `0x5C=0x72` 与 `0x62=0x00` 之间依次加入 `0x5D=0x0D`、`0x5F=0x01`，共 104 条初始化命令。截图明确注明 `0x5F` 的 `0x01=2 Lane`、`0x02=3 Lane`；ESP32-P4 主机使用 2 Lane。截图文件名为 `5418bbb3b140f4d088d990f7b79c5297.png`，由用户提供。
>
> 当前点屏配置为 **RGB888、2 Lane @ 1000Mbps、80MHz DPI**，HSA/HBP/HFP=`8/28/40`，VSA/VBP/VFP=`8/20/180`，总时序 `796×2128`，计算刷新率约 **47.23Hz**。采用突发模式（`JD9366TC_NON_BURST=0`），消隐期禁止进入 LP（`JD9366TC_DISABLE_LP=1`）。当前 RGB888 的像素流按 `80MHz×24bit/2 Lane` 计算为每 Lane 960Mbps；保留 80MHz，不启用原有 120MHz 条件分支。厂家模组规格书第 14 页 UI 最小 1ns，对应每 Lane 上限 1000Mbps。
>
> 当前默认 `JD9366TC_TEST_PATTERN=0`，通过 `MIPI_DSI_PATTERN_NONE` 关闭硬件彩条并启用 DSI bridge 的 framebuffer 输出，启动 LVGL 9.5.0 的 `lv_demo_widgets`。显示层使用 RGB888、720×1920 竖屏、PSRAM 中两块各 345600 像素的绘制缓冲，采用部分刷新；全局 `CONFIG_LV_COLOR_DEPTH=16` 保持不变，构建配置已启用 RGB888 软件绘制支持。BOOT 键 GPIO35 可切换横竖屏，本批次无触摸。默认 `JD9366TC_ENABLE_DSI_READBACK=0`，视频启动后不发送面板回读命令，仅通过 MMIO 记录主机状态，排除模式切换对 framebuffer 连续输出的影响；若手动启用回读，保留原有视频模式恢复逻辑。
>
> **2026-09-08 用户已确认 LVGL 实物画面正常**：采用关闭面板回读与硬件彩条的版本，通过 COM107 烧录至 ESP32-P4 v1.3（MAC `80:f1:b2:d1:33:ee`），各分段写入校验通过。该实机固件 ELF SHA256 前缀为 `1fbaf5ce0`，本地启动日志 `build/jd9366tc_lvgl_no_readback_boot_20260908_121225.log` 确认 `lv_demo_widgets` 已加载、RGB888 双缓冲生效；`CMD_MODE=0`、`LPCLK=0x03`，主机颜色编码 `0x05`，`INT0/INT1` 快照均为 0。15 秒日志采集期间未发现崩溃，并记录到 BOOT 键切换横屏事件；旋转画面效果尚未单独确认。

> 像素格式依据：实测 `0x0C=0x70`，DPI 字段 `[6:4]=7` 对应 RGB888，而旧主机颜色编码为 `0x00`（RGB565），两端格式不一致。模组规格书第 4 页也注明 8-bit 色深、16.7M 色。因此将 LVGL、framebuffer、DPI 输入/输出统一为 RGB888，并在初始化结构体中直接设置输入/输出格式。Page 0x08 回读 `0x5D=0x0D`、`0x5F=0x01`，确认厂家 Lane 配置已写入；访问后恢复 Page 0。

> 回读限制与黑屏修复依据：ESP-IDF v5.5.4 的 `components/hal/mipi_dsi_hal.c` 中，`mipi_dsi_hal_host_gen_read_short_packet()` 会关闭视频模式，返回时不恢复。初始化后回读会把主机留在命令模式，阻断视频和硬件彩条。诊断分支保存并恢复 `MODE_CFG.CMD_VIDEO_MODE`，实机日志确认 `读取前=0，读取后=1，恢复后=0`，但仅恢复模式时 LVGL 仍只有背光；默认关闭整个面板回读流程后，用户确认 LVGL 显示正常。因此正常运行必须保持回读关闭，不能把模式寄存器恢复视为 framebuffer 连续输出的充分保证。诊断分支依赖 P4 私有寄存器，升级 IDF 后需复核 HAL 行为。

## BOOT 键横竖屏切换

> ⚠️ 本分支不编译 `rotate_key.c`：桌搭固定横屏。以下说明沿用自 `mipi_lcd` 分支。

`main/rotate_key.c`（GPIO35）：按一次在横竖屏间切换，面板无关，所有屏生效。按物理长宽判定方向（物理竖屏时 0° 为竖、90° 为横），初始方向沿用面板描述的 `init_rotation`。中断只发通知，消抖与 LVGL 操作在任务里做（`lvgl_port_lock` 内），长按不连续翻转。**只在 0°/90° 之间切**：180°/270° 依赖 PPA 整块翻转，而 `esp_lvgl_port` 在 PPA 失败时会静默回退未旋转原图，表现为"设了却没反应"。

## 桌面钢琴（条形屏）

> ⚠️ 本分支不编译 `ui_piano.c` / `piano_audio.c`。以下说明沿用自 `mipi_lcd` 分支；注意其中
> `CODEC_I2C_BACKWARD_COMPATIBLE` 的说法已作废——全仓已统一新版 `i2c_master` 驱动，该项必须为 `n`。

`main/lvgl_demo.h` 的 `LVGL_APP_PIANO` 开关：为 GX610 12 寸 1920×140 横屏设计的钢琴 UI（`ui_piano.c`，纯 LVGL、按逻辑分辨率自适应，换屏也能用），发声走 `piano_audio.c`：ES8389 codec + I2S + 内置加法合成器，纯实时合成无采样文件，依赖 `espressif/esp_codec_dev`（必须开 `CODEC_I2C_BACKWARD_COMPATIBLE`，否则新版 i2c_master 与触摸的 legacy i2c 驱动冲突）。多点触摸事件经 `touch_listener` 直通钢琴 UI，支持和弦。

## 构建与烧录

本机 `export.ps1` 会找错 venv，必须显式指定；另外 `components-file.espressif.com` 在本网络不可达，组件解析要走官方中国镜像：

```powershell
$env:IDF_PATH="C:\Espressif\frameworks\esp-idf-v5.5.4"
$env:IDF_TOOLS_PATH="C:\Espressif"
$env:IDF_PYTHON_ENV_PATH="C:\Espressif\python_env\idf5.5_py3.11_env"
$env:IDF_COMPONENT_STORAGE_URL="https://components-file.espressif.cn"
& "$env:IDF_PATH\export.ps1" | Out-Null; idf.py build
```

烧录（首次或素材变更时会一并烧 `srmodels.bin` 与 `app_assets.bin`）：

```powershell
idf.py -p <串口> flash monitor
```

## 关键配置（血泪坑，缺一不显示）

`sdkconfig.defaults` 里这几项是 6.2 屏能正常点亮的**必要条件**——移植等价的驱动代码却花屏/崩溃/白屏，根因几乎都在配置而非驱动：

- **`CONFIG_IDF_EXPERIMENTAL_FEATURES=y`** —— **花屏根因**。P4 上它关系到 200MHz PSRAM / MSPI 时序；本工程代码 XIP on PSRAM，缺此项时高速 PSRAM 时序偏差会悄悄损坏 framebuffer/DSI 配置 → 花屏但不崩溃。
- **`CONFIG_ESP_TASK_WDT_EN=n`** —— 大屏（1280×452）+ 软件旋转的首屏渲染占住 CPU 超过默认 5s 看门狗超时，否则 IDLE 饿死 panic。
- **`CONFIG_FREERTOS_HZ=1000`**、`CONFIG_FREERTOS_TIMER_TASK_STACK_DEPTH=4096` —— 与已验证范例对齐。
- **PSRAM**：`SPIRAM_MODE_HEX` + `SPEED_200M` + `XIP_FROM_PSRAM`；**Cache**：256KB / 128B line；`COMPILER_OPTIMIZATION_PERF`。
- **LVGL**：原生色深 16 位，各屏在显示设备层显式指定 RGB565/RGB888。本分支是产品固件，`LV_BUILD_DEMOS=n`；另需 `LV_FONT_FMT_TXT_LARGE=y` + `LV_USE_FONT_COMPRESSED=y`（中文大字库）和 `LV_USE_FS_STDIO`（字体素材从 `/app_assets` 读）。
- **PPA / 基准测试**：`LVGL_PORT_ENABLE_PPA`、`LV_USE_DEMO_BENCHMARK`、`LV_USE_SYSMON` + `LV_USE_PERF_MONITOR`，见下文两节。

> ⚠️ **改 `sdkconfig.defaults` 不会影响已存在的 `sdkconfig`**——IDF 只在首次生成时读取默认值。改完必须确认目标项在 `sdkconfig` 里的实际取值（`grep CONFIG_XXX sdkconfig`），否则就是空改：构建照样通过，配置一项没生效。本工程 `sdkconfig` 已入库，两个文件都要同步改。

### 代码侧三个必备约束

- **LVGL 任务栈 ≥ 16KB**（本分支在 `board_display.c` 的 `port_cfg.task_stack = pd->task_stack`）：`lv_demo_widgets` 的图表画坐标轴标签走 newlib 浮点 printf 吃栈，默认 7168 会栈溢出。
- **所有 LVGL API 必须在 `lvgl_port_lock()` 内调用**（`set_rotation` / indev 创建 / `lv_demo_widgets`）：否则与 esp_lvgl_port 渲染任务竞态，命中 `lv_inv_area` 的 `rendering_in_progress` 断言 → 死锁（白屏 / 看门狗）。
- **不要自己调 `lv_init()`**：`esp_lvgl_port` 会在它自己的 `taskLVGL` 里调用，并用任务通知阻塞 `lvgl_port_init()` 直到初始化完成（超时 5s）。抢先调只会让 port 那次变成空操作并打印 `lv_init: already initialized` 警告，还把初始化上下文挪到了 app_main 任务。`lvgl_port_init()` 返回后 LVGL 即已就绪，可直接用。

## 🚀 PPA 硬件旋转

`CONFIG_LVGL_PORT_ENABLE_PPA=y`：`esp_lvgl_port` 在 **`sw_rotate` 且旋转角 > 0** 时，改用 P4 的 PPA 外设做旋转，替代 CPU 逐像素软旋转；色彩格式按 RGB565 / RGB888 自动选择，两种我们都在用。

- **受益的屏**：AXS15260（6.2 寸）、GX610（12 寸）——只有这两块是 90° 旋转。
- **不受益**：JD9366 / JD9365 / FL7703 / ST7701 不旋转；ST7703 虽然 `sw_rotate = true` 但旋转角为 0，只会白占一块 PPA 缓冲。
- **内存**：开启后 `esp_lvgl_port` 不再分配 CPU 旋转用的 `draw_buffs[2]`，改由 PPA 自己的缓冲承担，占用基本持平。
- 官方文档建议配合 `LV_DRAW_SW_DRAW_UNIT_CNT=1`，本工程仍保持 `2`，孰优需实测。

## 📊 缓冲基准测试

改 `main/lvgl_demo.h` 的 `LVGL_DEMO_BENCHMARK` 为 `1` 重新编译，即用 `lv_demo_benchmark` 替代 `lv_demo_widgets` 跑固定场景分数。

启动时串口会打印一行**基准配置**，把跑分对应到具体缓冲参数：

```text
I lvgl: 📊 基准配置 | 缓冲 245760 px ×2 | RGB565 | dma=0 spiram=1 | direct=0 避撕裂=0 | 旋转 90° sw_rotate=1 PPA=硬件旋转
```

调参对比：改 `lcd_panel_desc_t` 的 `buffer_px` / `double_buffer` / `buff_spiram` / `direct_mode` / `sw_rotate`，或开关 `CONFIG_LVGL_PORT_ENABLE_PPA`，重新编译烧录对比。**每次只改一个变量，且固定同一块屏、同一份 demo**，否则数据不可比。

> `CONFIG_LV_USE_PERF_MONITOR=y` 会在屏幕右下角常驻 FPS/CPU 悬浮层——**跑日常 widgets demo 时也会显示**，不需要就把它和 `LV_USE_SYSMON` 关掉。`CONFIG_LV_USE_DEMO_BENCHMARK=y` 会让固件固定增大约 70KB（当前分区仍余 72%），不跑基准可关闭。

> 日志默认走 USB-JTAG（删 `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG` 可回到 UART 控制台）。
> ESP-Hosted WiFi 相关代码在 `main`/`p4-hosted-wifi-scan` 分支，本分支已移除。
