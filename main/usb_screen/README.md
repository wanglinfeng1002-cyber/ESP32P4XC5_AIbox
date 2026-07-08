# USB 副屏（显示-only）

把 ESP32-P4 + ST7703 720×720 屏当作 Windows 的 USB 扩展显示器（第二块屏）。
移植自乐鑫官方示例 [esp-iot-solution / usb_extend_screen](https://github.com/espressif/esp-iot-solution/tree/master/examples/usb/device/usb_extend_screen)，
裁剪为**仅显示**（去掉触控 HID 与音频 UAC），并把显示层接到本工程已有的 `st7703_lcd_init()`。

## 原理

```
[PC] Windows IDD 驱动 → 虚拟出一块显示器 → 抓该屏帧缓冲 → JPEG 压缩
        ↓  USB HS (480Mbps) Vendor Bulk 端点，自定义帧头 udisp_frame_header_t
[P4] tud_vendor_rx_cb 收帧 → 组帧(usb_frame) → 硬件 JPEG 解码 → esp_lcd_panel_draw_bitmap 直写 DPI framebuffer → ST7703
```

- USB 类：**Vendor（Bulk）**，VID `0x303A` / PID **`0x2987`**（显示-only）。
- 传输：PC 端 JPEG 压缩后推帧；P4 用硬件 JPEG 解码器解到面板自带的 2 个 DPI framebuffer，零拷贝切帧。
- PC 端虚拟显示分辨率：**1024×600**（当前 xfz1986 IDD 驱动实际推帧尺寸）。
- 物理面板分辨率：**720×720**。设备端把 1024×600 JPEG 解码后等比缩放居中贴到 720×720，中间保留黑边。

## 文件

| 文件 | 作用 |
|------|------|
| `usb_screen.c/.h` | 对外入口 `usb_screen_start(panel)` |
| `app_usb.c/.h` | TinyUSB 设备初始化（仅 Vendor）+ PHY(HS) |
| `app_vendor.c` | Vendor 接收回调、帧头解析、组帧、送显示 |
| `app_lcd.c/.h` | 硬件 JPEG 解码 + 直写面板（复用已初始化的 ST7703） |
| `usb_frame.c/.h` | 帧缓冲池（empty/filled 双队列） |
| `tusb/tusb_config.h` | TinyUSB 裁剪配置（仅 Vendor） |
| `tusb/usb_descriptors.c/.h` | 设备/配置/字符串描述符；Vendor 字符串携带分辨率/JPEG/FPS 参数供驱动解析 |

## 编译 / 烧录

设备侧默认即为副屏模式（`CONFIG_APP_USB_SCREEN_MODE=y`，见 `menuconfig → Application Mode`）。

```
idf.py set-target esp32p4
idf.py build flash monitor
```

关闭副屏、恢复 OV2710 摄像头预览：`menuconfig → Application Mode → 取消 "Run as USB extend screen"`。
（两种模式共用同一个 USB HS 口，不能同时启用。）

可调项：`menuconfig → USB Extend Screen Configuration`
- `USB_EXTEND_SCREEN_JPEG_QUALITY`（1–10，越大越清晰越占带宽）
- `USB_EXTEND_SCREEN_MAX_FPS`（USB 卡顿时下调）
- `USB_EXTEND_SCREEN_FRAME_LIMIT_B`（单帧 JPEG 上限）

> 改 PC 端虚拟分辨率需同时改 `USB_EXTEND_SCREEN_HEIGHT/WIDTH` 并确认 Windows 驱动实际推帧尺寸。
> 本工程物理屏仍固定 720×720，非 720×720 输入会在设备端等比缩放到面板。

## PC 端（Windows）

需要安装乐鑫的 **IDD（Indirect Display Driver）**：

1. 推荐：下载官方**已签名**驱动，双击安装（无需开测试模式）：
   https://dl.espressif.com/AE/esp-iot-solution/xfz1986_usb_graphic_250224_rc_sign.exe
2. 或自编译版驱动（需关闭驱动签名强制 / 开测试模式），源码：
   https://github.com/chuanjinpang/win10_idd_xfz1986_usb_graphic_driver_display
3. 安装后“显示适配器”下会多出一块显示器，系统设置里可作为扩展屏拖拽窗口。

> 驱动 INF 里 `DeviceName` 必须与设备 VID/PID 匹配：显示-only 用 `USB\VID_303A&PID_2987`。
> 仅支持 Windows 10 / 11。

## 硬件前提

- P4 的 **USB HS(OTG2.0)** 口接到 PC，且未被摄像头 UVC host 占用（本板有独立 HS 口给副屏）。
- ST7703 面板由 `st7703_lcd_init()` 正常点亮（2 个 DPI framebuffer、RGB565）。
