# ESP32-P4 ST7701 2.76 寸圆屏 + OV2710 视频直显 Demo

本分支用于验证 Sila P4+C5 AIbox 的 480×480 ST7701 MIPI-DSI 2.76 寸圆屏与 OV2710 MIPI-CSI 摄像头视频流。当前主路径已经从 LVGL image 刷新改为摄像头直显：

```text
OV2710 MIPI CSI -> esp_video -> PPA 中心裁切 480x480 -> ST7701 DSI framebuffer
```

这样可以避开“相机帧 -> LVGL image -> LVGL 渲染 -> DSI”的多级拷贝路径，刷新性能更接近 ESP-IDF 官方 `camera/mipi_isp_dsi` 与 `ppa/ppa_dsi` 示例。

## 组成

| 文件 | 作用 |
| :--- | :--- |
| `main/main.c` | 入口；初始化 AXP2101、ST7701、OV2710，并执行 PPA 到 DSI framebuffer 的视频直显 |
| `main/app_video.c/.h` | 基于 `esp_video` / V4L2 的 OV2710 打开、格式设置、缓冲申请、取帧和帧率日志 |
| `main/st7701_lcd.c/.h` | MIPI DSI 总线、ST7701 面板、背光和双 framebuffer 初始化 |
| `main/boards/sila-p4c5/pmu_axp2101.cpp/.h` | AXP2101 单路诊断；只开启 ALDO2=1.8V，关闭 ALDO3/4 |
| `main/lvgl_demo.c/.h` | 保留的 LVGL + GT911 接入代码，便于后续叠加触摸 UI；当前视频热路径不经过 LVGL |
| `components/XPowersLib` | AXP2101 驱动依赖 |

## 当前视频路径

当前 OV2710 使用 `1280x720 RAW10 25fps` 传感器模式，`esp_video` 输出 RGB565。由于屏幕是 480×480，主程序使用 PPA SRM 做中心裁切：

- 输入：OV2710 RGB565 帧。
- 裁切：从 1280×720 中心裁出 480×480。
- 输出：优先写入 ST7701 DPI panel 自带双 framebuffer。
- 显示：调用 `esp_lcd_panel_draw_bitmap()` 切换/刷新 DSI framebuffer。

启动后重点观察日志：

```text
DSI 双 framebuffer 已接入视频直刷
PPA 中心裁切直显就绪：... panel_fb=是
摄像头预览帧率：xx.x fps
```

如果 `panel_fb=是`，表示 PPA 输出直接落在 DSI framebuffer 上，显示路径没有额外 LVGL 渲染拷贝。

## 引脚与电源

| 信号 | P4 GPIO |
| :--- | :--- |
| LCD_RST | IO26 |
| LCD_BL（高电平点亮） | IO30 |
| OV2710 SCCB SCL | IO8 |
| OV2710 SCCB SDA | IO7 |
| AXP2101 / GT911 I2C SCL | IO29 |
| AXP2101 / GT911 I2C SDA | IO28 |
| GT911 INT | IO27 |
| GT911 RST | 无（NC） |

MIPI DSI 与 MIPI CSI 数据/时钟使用 ESP32-P4 专用 PHY 引脚，不是普通 GPIO。

当前为临时电源诊断模式：AXP2101 只开启 `ALDO2=1.8V`，明确关闭 ALDO3、ALDO4；主程序随后停止，不初始化屏幕和 OV2710，以便单独测量 C1V8 支路电流。驱动不会调用 XPowersLib 的 `init()`，也不配置充电、DCDC、ADC、燃料计或中断。

## 关键配置

主要配置在 `sdkconfig.defaults`：

- ESP32-P4 v1.x：`CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y`
- PSRAM：HEX / 200MHz，用于 DSI framebuffer 和摄像头缓冲。
- Flash：16MB。
- 分区表：`partitions.csv`，factory 分区 8MB。
- 摄像头：`CONFIG_CAMERA_OV2710=y`
- OV2710 模式：`CONFIG_CAMERA_OV2710_MIPI_RAW10_1280X720_25FPS=y`
- SCCB：I2C0，SDA=IO7，SCL=IO8。
- 视频输出：RGB565。
- 帧率日志：`CONFIG_EXAMPLE_ENABLE_PRINT_FPS_RATE_VALUE=y`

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

烧录可使用构建输出中的 `idf.py -p <串口> flash monitor`，或使用 `build/flash_args`。

## 优化依据

当前实现对齐 ESP-IDF 官方示例的思路：

- `examples/peripherals/camera/mipi_isp_dsi`：相机/ISP 输出直接绑定显示 framebuffer。
- `examples/peripherals/ppa/ppa_dsi`：PPA 处理后直接调用 `esp_lcd_panel_draw_bitmap()` 输出到 DSI。

因此本工程避免在视频热路径中使用 LVGL image 控件。后续如果需要触摸按钮、状态栏或拍照 UI，建议把 LVGL 作为低频 UI 层，视频画面仍保持 DSI framebuffer 直显。
