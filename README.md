# ESP32-P4 ST7703 MIPI-DSI 屏幕 + LVGL（mipi_lcd 分支）

ESP32-P4 驱动 720×720 ST7703 MIPI-DSI 屏幕，用 LVGL 显示 `lv_demo_widgets`，并支持 GT911 触摸。

## 组成

| 文件 | 作用 |
| :--- | :--- |
| `main/st7703_lcd.c/.h` | MIPI DSI 总线 + ST7703 面板 + 背光初始化 |
| `main/lvgl_demo.c/.h` | LVGL + esp_lvgl_port 接入 DSI 显示 + GT911 触摸 + `lv_demo_widgets` |
| `main/main.c` | 入口：初始化屏幕 → 启动 LVGL demo |

依赖：`waveshare/esp_lcd_st7703`、`lvgl/lvgl ~9.4`、`espressif/esp_lvgl_port ~2.7`、`espressif/esp_lcd_touch_gt911`。

## 引脚（本板 AIbox）

| 信号 | P4 GPIO |
| :--- | :--- |
| LCD_RST | IO26 |
| LCD_BL（背光，高=亮） | IO30 |
| TP_SCL | IO29 |
| TP_SDA | IO28 |
| TP_INT | IO27 |
| TP_RST | 无（NC） |

MIPI DSI 数据/时钟为 P4 专用 DSI PHY 引脚（非普通 GPIO）。屏幕参数：2-lane / 480Mbps，DPI 46MHz / RGB565 / 双帧缓冲（PSRAM）。

## 构建与烧录

```powershell
cd E:\ESP32P4\ESP32P4C5_AIbox
cmd /c "call `"C:\Espressif\frameworks\esp-idf-v5.5.4\export.bat`" && idf.py set-target esp32p4 && idf.py -p <串口> flash monitor"
```

## 关键配置（sdkconfig.defaults）

- **PSRAM**：`SPIRAM_MODE_HEX` + `SPEED_200M`（MIPI 帧缓冲必需；若开机 PSRAM 初始化失败可降速）
- **分区**：`partitions.csv`，factory = 3M（LVGL 固件 >1MB）
- **LVGL**：RGB565、堆内存分配、`LV_USE_DEMO_WIDGETS`

> 日志默认走 USB-JTAG（删 `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG` 可回到 UART 控制台）。
> ESP-Hosted WiFi 相关代码在 `main`/`p4-hosted-wifi-scan` 分支，本分支已移除。
