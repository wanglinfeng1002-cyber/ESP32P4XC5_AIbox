**简体中文** | [English](README_EN.md)

# ESP32-P4 USB 副屏（AXS15260D / JD9365TX）

本分支用于把 Sila P4+C5 AIbox 的 AXS15260D 6.2 寸 MIPI-DSI 屏作为 Windows USB 扩展显示器（含触摸回传与驱动 U 盘：设备以 MSC 曝露内置的 Windows 驱动安装包，插上即装）。默认启动 USB 副屏模式；关闭该模式后，可运行 OV2710 MIPI-CSI 摄像头直显。

当前 `sdkconfig` 选择 JD9365TX 5.08 寸 720×720；也支持 AXS15260D 6.2 寸 452×1280（Windows 横屏 1280×452）。下文竖屏参数用于 AXS15260D，切换面板时须同步 Windows 宽高。

副屏已补齐流式组帧、断线/超时恢复、JPEG 尺寸与跨度校验、HID 可靠发送及 MSC 扇区写优化。显示采用三 framebuffer 按刷新事件安全复用，输入 JPEG 池默认四个；两级解码/PPA 流水线继续并行。实现依据、内存变化及验收边界见 [可靠性修复说明](main/usb_screen/可靠性修复说明.md)，回归方法见 [测试说明](tests/README.md)。

AXS15260D 已完成烧录、USB 枚举、Windows 画面、触摸和驱动盘文件读回验证；用户随后反馈开机时屏幕四周闪烁，该问题仍待定位，不能视为已修复。JD9365TX 本轮只完成构建验证。

## 操作系统支持

| 操作系统 | 当前状态 | 说明 |
| :--- | :--- | :--- |
| Windows 10 / 11 | 支持 | 安装 U 盘内的 Windows IDD 驱动后，可作为 1280×452 扩展显示器并回传触摸。 |
| macOS | 不支持副屏显示 | macOS 可以挂载标准 MSC 驱动 U 盘，也可能枚举 HID 触摸接口，但当前没有 macOS 主机端显示驱动，Vendor Bulk 接口不会被系统识别为显示器。 |

当前 USB 显示链路不是标准 DisplayPort Alt Mode、USB 视频类或免驱显示协议，而是 Windows IDD 驱动与设备端 Vendor Bulk 协议配套工作。要在 macOS 上输出画面，需要另行开发 macOS 主机端程序；要出现在系统显示设置中并作为真正扩展屏使用，还需要实现 macOS 虚拟显示方案。U 盘目前只预置 Windows 安装包，没有可用的 macOS 驱动。

## 默认 USB 副屏路径

```text
Windows IDD 虚拟显示器 1280x452
    -> JPEG 压缩
    -> USB HS Vendor Bulk（最新帧优先，积压即丢）
    -> ESP32-P4 硬件 JPEG 解码为 RGB888（流水线级1）
    -> PPA 硬件旋转 90 度直写 DPI 三 framebuffer（流水线级2，按刷新边界安全复用）
    -> AXS15260D 452x1280 面板扫描输出

触摸：AXS15260 INT(GPIO27) -> 防抖滤波 -> 旋转映射 -> HID 触摸屏 -> Windows
```

AXS15260D 的面板原生坐标是 452×1280，Windows 侧使用横屏 1280×452。全程 RGB888，旋转由 PPA 硬件完成，解码与旋转两级流水线并行。触摸坐标映射与显示旋转互逆。详见 `main/usb_screen/README.md`。

## 组成

| 文件 | 作用 |
| :--- | :--- |
| `main/main.c` | 初始化 AXP2101、AXS15260D，并按配置启动 USB 副屏或 OV2710 预览 |
| `main/axs15260_lcd.c/.h` | AXS15260D MIPI DSI、RGB888 framebuffer、背光初始化 |
| `components/esp_lcd_axs15260` | AXS15260D 面板初始化命令、DPI 包装层和触摸底层驱动 |
| `main/usb_screen/` | TinyUSB Vendor+HID、帧缓冲、JPEG 解码、PPA 旋转与触摸回传 |
| `main/app_video.c/.h` | 非 USB 模式下的 OV2710 V4L2 取帧路径 |
| `main/boards/sila-p4c5/pmu_axp2101.cc/.h` | AXP2101 初始化与外设电源配置 |
| `components/XPowersLib` | AXP2101 驱动依赖 |

## 面板参数与硬件依据

当前 AXS15260D 链路参数：

- 物理分辨率：452×1280。
- 应用横屏分辨率：1280×452。
- MIPI DSI：2 Lane，Lane 速率 1000Mbps。
- DPI 像素时钟：48MHz。
- 像素格式：RGB888，24bpp。
- framebuffer：USB 副屏模式 3 个，摄像头模式 2 个。
- 面板初始化与 DPI 时序来源：`components/esp_lcd_axs15260/include/esp_lcd_axs15260.h` 及组件内厂家初始化序列。
- 移植基线：本机已知可用工程 `E:\ESP32P4\esp32p4_6.2in_axs15260d`。

## 引脚与电源

| 信号 | P4 GPIO |
| :--- | :--- |
| LCD_RST | IO26 |
| LCD_BL（高电平点亮） | IO30 |
| AXS15260D TP_INT | IO27 |
| AXS15260D TP_SDA / AXP2101 SDA | IO28 |
| AXS15260D TP_SCL / AXP2101 SCL | IO29 |
| OV2710 SCCB SDA | IO7 |
| OV2710 SCCB SCL | IO8 |

MIPI DSI 与 MIPI CSI 数据、时钟使用 ESP32-P4 专用 PHY 引脚。

触摸注意事项（本板已验证）：TP_RST 与 LCD_RST 共用 IO26，触摸驱动必须传 rst=NC；触摸与 AXP2101 共享 I2C1 总线；触摸任务为 INT 事件驱动，空闲期不读 I2C。Windows 侧首次使用需在"控制面板 -> 平板电脑设置 -> 设置"把触摸映射到副屏。

AXP2101 上电配置：

| 电源 | 电压 |
| :--- | :--- |
| ALDO2 | 1.8V |
| ALDO3 | 1.5V |
| ALDO4 | 3.3V |

## 关键配置

主要默认配置位于 `sdkconfig.defaults`：

- `CONFIG_APP_USB_SCREEN_MODE=y`：默认启用 USB 副屏。
- `CONFIG_APP_USB_TOUCH_ENABLE=y`：触摸回传；关闭后仍有 MSC，复合设备继续使用 PID 0x2986。
- `CONFIG_USB_EXTEND_SCREEN_WIDTH=1280`。
- `CONFIG_USB_EXTEND_SCREEN_HEIGHT=452`。
- `CONFIG_USB_EXTEND_SCREEN_MAX_FPS=40`。
- `CONFIG_USB_EXTEND_SCREEN_FRAME_LIMIT_B=2000000`。
- `CONFIG_USB_EXTEND_SCREEN_BUFFER_COUNT=4`：JPEG 输入池大小，可调 3～6。
- ESP32-P4 v1.x、16MB Flash、HEX 200MHz PSRAM。
- `CONFIG_IDF_EXPERIMENTAL_FEATURES=y`：**必需**。200MHz PSRAM + XIP 缺此项时 MSPI 时序偏差
  会静默损坏 DSI framebuffer（整屏不显示/花屏且无任何报错），本板已两次实测踩坑。
- PSRAM XIP、L2 Cache 256KB、Cache Line 128B，与已知可用 AXS15260D 工程保持一致。
- OV2710 备用路径使用 1280×720 RAW10 25fps，`esp_video` 输出 RGB565。

关闭 `CONFIG_APP_USB_SCREEN_MODE` 后，摄像头路径从 1280×720 中心裁出 1280×452，使用 PPA 旋转并转换为 452×1280 RGB888 后写入 DSI framebuffer。

## ESP32-P4X（ESP32-P4 芯片 v3.x）适配说明

本仓库各分支自 2026-09 起以 **ESP32-P4X**（ESP32-P4 芯片版本 v3.x，实测 v3.2）为目标板，
使用 ESP-IDF **v5.5.5**（v3.x 最低要求 v5.5.3 / v6.0）。v3.x 与 v1.x 固件**互不兼容**，
把 v1.x 固件烧进 P4X 会下载失败或起不来。本分支已做的改动：

- `sdkconfig.defaults*` / `sdkconfig`：`CONFIG_ESP32P4_SELECTS_REV_LESS_V3=n`、
  `CONFIG_ESP32P4_REV_MIN_300=y`（v3.0/v3.1/v3.2 都能启动）、`CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400=y`。
  旧 v1.x 板改回 `=y / REV_MIN_100 / 360 MHz`。
- **DSI PHY 时钟**：旧宏 `MIPI_DSI_PHY_CLK_SRC_DEFAULT` 固定为 `PLL_F20M`，v3.x 的 PHY PLL 参考源只剩
  XTAL/APLL/CPLL/SPLL/MPLL，`esp_lcd_new_dsi_bus` 会直接 `abort()`；所有屏驱动的 `phy_clk_src` 已改为 `0`
  （由驱动按芯片版本自动选：v1.x → PLL_F20M，v3.x → XTAL）。
- **ESP-Hosted SDIO 只能 1-bit**（用到 C5 联网的分支）：P4X 板 4-bit 模式下 D2/D3（P4 IO16/IO17 ↔ C5
  GPIO14/GPIO13）读回位被置 1，ROM 下载模式和运行态都失败；`CONFIG_ESP_HOSTED_SDIO_1_BIT_BUS=y`，
  D1=IO15 作中断线。硬件修好 D2/D3 后改回 4-bit。P4 经 SDIO 给空白 C5 首刷固件的流程见 `main` 分支。
- **AXP2101**：P4X 板上电默认 `DCDC3=0.9V 开`，新版电源树未确认 DCDC3 负载前，板级代码不再关闭
  DCDC3（原 v1.x 板代码会关）。AXP 在 I2C1（IO28/29）地址 0x34，`AXP_IRQ=IO6`，均已实测。
- **esp_video**（用摄像头的分支）：1.3.1 在 v3.x 上启动 ISP 报 `subwindow exceeds window range`
  （AWB 参数未清零），需升级到 ≥ 2.2.0（本仓库用 `^2.4.1`）。
- Windows 构建注意：组件仓库用 `components-file.espressif.cn` 镜像；VS Code 扩展导出的 `ESP_IDF_VERSION`
  必须是 `5.5`（major.minor），写成 `5.5.5` 会让 Wi-Fi Remote 配置整段消失。详见 `main` 分支 README。

各分支在 P4X 上的实机验证状态以该分支提交说明为准；未注明"已验证"的表示只做了编译验证。

## 构建

```powershell
cd E:\ESP32P4\ESP32P4C5_AIbox
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
$env:IDF_TOOLS_PATH = 'C:\Espressif'
$env:IDF_PYTHON_ENV_PATH = 'C:\Espressif\python_env\idf5.5_py3.11_env'
cmd /c '"C:\Espressif\frameworks\esp-idf-v5.5.4\export.bat" && idf.py build'
```

构建成功标志：

```text
Project build complete.
```

烧录后需要继续通过串口日志和实际画面确认面板初始化、首帧方向、颜色与完整显示区域；仅构建成功不能证明硬件显示已经正常。
