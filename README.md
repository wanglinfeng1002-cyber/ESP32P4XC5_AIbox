# ESP32-P4 MIPI-DSI 屏幕 + LVGL

ESP32-P4 驱动 720×720 ST7703（4 寸）和 452×1280 AXS15260（6.2 寸）两种 MIPI-DSI 屏，用 LVGL 显示 `lv_demo_widgets`，两种屏共用同一 DSI 接口与同一组引脚，编译期二选一。

## 架构：面板描述表

一块屏 = 一份 `lcd_panel_desc_t`（见 `main/lcd_panel.h`）：把显示接入参数（分辨率 / 色彩格式 / 缓冲 / 旋转 / 任务栈）+ 面板初始化函数 + 触摸挂载函数打包成一个结构体。每块屏在自己的 `.c` 里填一份并导出，通用代码只认这个结构体，**没有分散的 `#if`**。

| 文件 | 作用 |
| :--- | :--- |
| `main/lcd_panel.h` | 面板抽象 `lcd_panel_desc_t` + 各屏 `extern` 声明 |
| `main/st7703_4in_lcd.c/.h` | 4 寸 ST7703 面板初始化 + GT911 触摸，填 `lcd_panel_st7703_4in` |
| `main/axs15260_6_2in_lcd.c/.h` | 6.2 寸 AXS15260 面板初始化 + 内置触摸，填 `lcd_panel_axs15260_6_2in` |
| `main/st7701_2_76in_lcd.c/.h` | 2.76 寸 ST7701 面板初始化 + CST826 触摸，填 `lcd_panel_st7701_2_76in` |
| `main/st7701_2_1in_lcd.c/.h` | 2.1 寸 ST7701 面板初始化（无触摸），填 `lcd_panel_st7701_2_1in` |
| `main/lvgl_demo.c/.h` | 通用 `lvgl_start(desc, …)`：按描述表接入 esp_lvgl_port 显示 + 触摸 + `lv_demo_widgets`（零 `#if`） |
| `main/lcd_panel_select.h` | 用 `#define LCD_PANEL_ACTIVE lcd_panel_xxx` 选当前屏 |
| `main/main.c` | 统一配置 6 个 IO → `pd->lcd_init` → `lvgl_start` |

### 换屏 / 加新屏

- **换屏**：改 `main/lcd_panel_select.h` 里 `LCD_PANEL_ACTIVE` 指向 `lcd_panel_st7703_4in` / `lcd_panel_axs15260_6_2in` / `lcd_panel_st7701_2_76in` / `lcd_panel_st7701_2_1in`，重新编译。
- **加新屏**：① 写一个 `xxx_lcd.c`（实现 `lcd_init`/`touch_attach`，填一份 `lcd_panel_desc_t`）；② 在 `main/lcd_panel.h` 加一行 `extern`；③ 在 `lcd_panel_select.h` 指向它。**其他文件一律不动。**

依赖：`waveshare/esp_lcd_st7703`、本地 `components/esp_lcd_axs15260`、`lvgl/lvgl 9.5.0`、`espressif/esp_lvgl_port ~2.7`、`espressif/esp_lcd_touch_gt911`。LVGL 由 `esp_lvgl_port` 后台任务驱动。

## 引脚（本板 AIbox，两屏共用，统一在 `main.c` 配置）

| 信号 | P4 GPIO |
| :--- | :--- |
| LCD_RST | IO26 |
| LCD_BL（背光，高=亮） | IO30 |
| TP_SDA | IO28 |
| TP_SCL | IO29 |
| TP_INT | IO27 |
| TP_RST | 无（NC） |

MIPI DSI 数据/时钟为 P4 专用 DSI PHY 引脚（非普通 GPIO）。

| | ST7703（4 寸） | AXS15260（6.2 寸） |
| :--- | :--- | :--- |
| 分辨率 | 720×720 | 452×1280（横屏旋转 90° → 1280×452） |
| DSI | 2-lane / 480Mbps，DPI 46MHz | 2-lane / 1000Mbps，DPI 48MHz |
| 色彩 | LVGL 与 DPI 均 RGB565 | LVGL 与 DPI 均 RGB888 |
| LVGL 缓冲 | 局部缓冲 `h×50`，DMA 缓冲 | PSRAM 双局部缓冲（各 ¼ 屏），软件旋转 |

> AXS15260 软件旋转模式下禁止直接用 DPI framebuffer + `avoid_tearing`（行宽变化会越界花屏）；LVGL 接入同时保留 DPI 数据面板与 vendor 控制面板。

## 构建与烧录

```powershell
cd E:\ESP32P4\ESP32P4C5_AIbox
cmd /c "call `"C:\Espressif\frameworks\esp-idf-v5.5.4\export.bat`" && idf.py set-target esp32p4 && idf.py -p <串口> flash monitor"
```

## 关键配置（血泪坑，缺一不显示）

`sdkconfig.defaults` 里这几项是 6.2 屏能正常点亮的**必要条件**——移植等价的驱动代码却花屏/崩溃/白屏，根因几乎都在配置而非驱动：

- **`CONFIG_IDF_EXPERIMENTAL_FEATURES=y`** —— **花屏根因**。P4 上它关系到 200MHz PSRAM / MSPI 时序；本工程代码 XIP on PSRAM，缺此项时高速 PSRAM 时序偏差会悄悄损坏 framebuffer/DSI 配置 → 花屏但不崩溃。
- **`CONFIG_ESP_TASK_WDT_EN=n`** —— 大屏（1280×452）+ 软件旋转的首屏渲染占住 CPU 超过默认 5s 看门狗超时，否则 IDLE 饿死 panic。
- **`CONFIG_FREERTOS_HZ=1000`**、`CONFIG_FREERTOS_TIMER_TASK_STACK_DEPTH=4096` —— 与已验证范例对齐。
- **PSRAM**：`SPIRAM_MODE_HEX` + `SPEED_200M` + `XIP_FROM_PSRAM`；**Cache**：256KB / 128B line；`COMPILER_OPTIMIZATION_PERF`。
- **LVGL**：原生色深 16 位，各屏在显示设备层显式指定 RGB565/RGB888；`LV_USE_DEMO_WIDGETS`。

### 代码侧两个必备约束

- **LVGL 任务栈 ≥ 16KB**（`lvgl_start` 里 `port_cfg.task_stack = pd->task_stack`）：`lv_demo_widgets` 的图表画坐标轴标签走 newlib 浮点 printf 吃栈，默认 7168 会栈溢出。
- **所有 LVGL API 必须在 `lvgl_port_lock()` 内调用**（`set_rotation` / indev 创建 / `lv_demo_widgets`）：否则与 esp_lvgl_port 渲染任务竞态，命中 `lv_inv_area` 的 `rendering_in_progress` 断言 → 死锁（白屏 / 看门狗）。

> 日志默认走 USB-JTAG（删 `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG` 可回到 UART 控制台）。
> ESP-Hosted WiFi 相关代码在 `main`/`p4-hosted-wifi-scan` 分支，本分支已移除。
