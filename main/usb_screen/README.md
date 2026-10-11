# USB 副屏（显示 + 触摸 + 驱动 U 盘）

当前默认面板为 ST7701 2.1 寸圆屏（480×480，RGB565，无触摸，HID 接口随之关闭），Windows 副屏分辨率为 480×480，不旋转。AXS15260D 6.2 寸（452×1280，RGB888）为可选面板，Windows 副屏 1280×452，PPA 旋转 90°，触摸作逆变换后以 HID 回传 Windows；同时以 MSC U 盘曝露 `assets` FAT 分区，内置 Windows 驱动安装包。实现基于乐鑫 `usb_extend_screen` 示例，显示走 Vendor Bulk，触摸走 HID，U 盘走 MSC，不含音频 UAC。ST7701 2.8 寸保留为可选配置。

AXS15260 触摸使用 I2C1 地址 0x3B、GPIO27 下降沿，空闲期等待中断，按下期间 20ms 跟踪；GPIO26 复位由 LCD 统一处理。触摸配置 `isr_service_installed=true`，复用板级共享 GPIO ISR 服务。

2.8 寸显示不旋转，USB 产品字符串为 `R480x480`，HID 坐标为 480×480。CST826 地址为 0x15，复用 AXP2101 的 I2C1 GPIO28/29，按分支已验证方式每 20ms 轮询；触摸初始化不操作与 LCD 共用的 GPIO26 复位线。显示采用三个 DPI 缓冲，JPEG/PPA 全链路使用 RGB565。

触摸读取连续失败达到 200ms 后，无论当前按下还是空闲都会报告故障；按下状态立即解除，日志每五秒最多一条。检测程序将此错误保持为失败，不允许之前的触摸按下/抬起记录覆盖后续掉线。

## 平台支持边界

- Windows 10 / 11：已支持。Windows IDD 驱动创建虚拟扩展显示器、压缩画面并通过 Vendor Bulk 发送，设备端完成 JPEG 解码、旋转和显示；HID 接口负责触摸回传。
- macOS：当前不支持副屏显示。系统可以挂载 MSC U 盘，也可能把复合设备中的 HID 接口识别为输入设备，但没有 macOS 显示驱动向 Vendor Bulk 接口发送画面，因此不会出现在“系统设置 -> 显示器”中。
- 当前协议不是 DisplayPort Alt Mode、USB 视频类或其他系统免驱显示协议，不能仅靠修改 USB 描述符获得 macOS 扩展屏功能。
- macOS 镜像显示需要开发与当前帧协议兼容的主机应用；真正的系统扩展屏还需要 macOS 虚拟显示实现。上述两条路径目前均未实现和验证。
- `assets` 分区当前只有 Windows 签名安装包，不包含 `.pkg`、`.dmg` 或其他 macOS 驱动文件。

## 数据路径

```text
Windows IDD 生成 1280x452 虚拟显示器并压缩 JPEG
    -> USB HS 480Mbps Vendor Bulk
    -> tud_vendor_rx_cb 收帧组帧（最新帧优先，积压即丢）
    -> 级1：JPEG 硬件解码为 RGB888（双解码槽位）
    -> 级2：PPA 硬件旋转 90 度，直写 DPI 三 framebuffer（按刷新边界复用）
    -> AXS15260D 452x1280 面板扫描输出

AXS15260 触摸 INT(GPIO27) -> 触摸任务读 I2C -> 防抖滤波
    -> 旋转映射到 Windows 横屏坐标 -> HID 触摸报文 -> Windows
```

解码与旋转是两级流水线，接收队列与解码槽位按最新帧优先回收。当前 AXS15260D 6.2 寸配置采用上述 90° 旋转链路。实际耗时以新增分阶段日志和板上验证为准，不能把历史 10～15ms 当作完整端到端延迟。修复与测试细节见 [可靠性修复说明](可靠性修复说明.md)。

## USB 形态与分辨率协商（重要）

- VID：`0x303A`。
- PID：**`0x2986`**（复合设备 Vendor+HID+MSC，Windows IDD 驱动绑 `MI_00`）。
  MSC 始终开启，关闭 `APP_USB_TOUCH_ENABLE` 后仍为复合设备，继续使用 `0x2986`；本工程不提供单接口 `0x2987` 形态。
  签名驱动 INF 只含这两个匹配项，PID 与接口形态不匹配会导致驱动绑错。
- 分辨率通过 **Product 字符串描述符**告知驱动，格式 `R<宽>x<高>`（如 `R1280x452`）。
  驱动源码 `sscanf("R%dx%d")` 只读 iProduct；官方示例把参数放接口字符串且写成 高x宽，
  实际从未生效（官方板恰好等于驱动默认 1024x600）。本工程已修正，勿回退。
- 默认最大帧率 40 FPS（`Fps` 字段随描述符下发，改后 PC 需拔插重枚举）。

## 触摸

- 面板内置 AXS15260 触摸，I2C 地址 0x3B，**复用 AXP2101 所在的 I2C1**（GPIO28/29）。
- **INT（GPIO27）事件驱动，空闲期绝不读 I2C**——空闲盲读会返回指针漫游乱帧。
- **RST 必须传 NC**：TP_RST 与 LCD_RST 共用 GPIO26，触摸驱动脉冲会把面板打黑屏。
- 防抖滤波（移植自已验证范例）：按下/抬起各需连续 2 帧确认（拖动不断裂）、
  ≤6px 抖动 3:1 加权融合、>80px 跳变需 2 帧确认（拦乱飘）。
- 坐标映射与显示 PPA 90 度旋转互逆：`win_x = 1279 - panel_y`，`win_y = panel_x`。
- Windows 默认把 HID 触摸映射到主屏，需一次性设置：
  控制面板 -> 平板电脑设置 -> 设置，按提示在副屏上点一下完成映射。

## 文件

| 文件 | 作用 |
| :--- | :--- |
| `usb_screen.c/.h` | 对外入口 `usb_screen_start(panel, i2c_bus)` |
| `app_usb.c/.h` | TinyUSB 设备与 USB HS PHY 初始化 |
| `app_vendor.c` | Vendor 帧头解析、组帧、最新帧优先消费与背压丢帧 |
| `app_lcd.c/.h` | JPEG 硬解码 + PPA 旋转两级流水线，三 framebuffer 安全复用 |
| `app_hid.c` | HID 报文队列、TinyUSB 任务串行发送与失败重试 |
| `app_touch.c/.h` | 触摸 INT 事件读取、防抖滤波、坐标映射 |
| `app_assets.c/.h` | assets WL 块设备与 MSC 扇区读写，FAT 由 PC 独占 |
| `app_msc.c` | MSC U 盘 SCSI 回调 |
| `usb_frame.c/.h` | 帧缓冲池、empty/filled 队列与最新帧优先取帧 |
| `tusb/tusb_config.h` | TinyUSB Vendor/HID 配置 |
| `tusb/usb_descriptors.c/.h` | 复合描述符、分辨率参数字符串、触摸 HID 报告描述符 |

## 配置

设备侧默认 `CONFIG_APP_USB_SCREEN_MODE=y`；关闭后切换 OV2710 摄像头预览（共用 USB HS，不能同时运行）。

`menuconfig -> USB 扩展副屏配置`：

- `APP_USB_TOUCH_ENABLE`：触摸回传开关，开关均使用复合设备 PID 0x2986。
- `USB_EXTEND_SCREEN_WIDTH` / `HEIGHT`：Windows 横屏分辨率，1280×452。
- `USB_EXTEND_SCREEN_JPEG_QUALITY`：JPEG 质量 1-10，当前 6。
- `USB_EXTEND_SCREEN_MAX_FPS`：最大帧率，当前 40。
- `USB_EXTEND_SCREEN_FRAME_LIMIT_B`：单帧 JPEG 上限，2000000 字节。
- `USB_EXTEND_SCREEN_BUFFER_COUNT`：输入 JPEG 帧池，默认 4 个，可选 3～6。

改分辨率时必须同步确认：Product 字符串（自动跟随 Kconfig）、`app_vendor.c` 帧尺寸校验、`app_lcd.c` PPA 输出尺寸、HID 报告描述符逻辑范围。

## 驱动 U 盘（assets 分区）

- 分区表 `assets, data, fat, 0x610000, 0x7F0000`（约 7.9MB，紧接 6MB factory 之后），wear levelling FAT。
- 工程根目录 `assets/` 的内容在构建时经 `fatfs_create_spiflash_image` 打成镜像，
  随 `idf.py flash` 烧录；当前预置 `usb_graphic_250224.exe`（签名版驱动）与 `readme.txt`。
- PC 插入设备即出现 "Driver Disk" U 盘，双击 exe 装驱动后拔插一次即可点亮副屏。
- macOS 可挂载该 U 盘，但其中没有 macOS 显示驱动，挂载成功不代表副屏功能可用。
- 分区可写：PC 侧可直接更新 U 盘里的驱动文件，无需重烧固件。
- 需要 `CONFIG_FATFS_LFN_HEAP=y`（长文件名），已入 sdkconfig.defaults。

## Windows 驱动

设备 U 盘里自带安装包，也可从以下渠道获取：

1. 已签名安装包：<https://dl.espressif.com/AE/esp-iot-solution/xfz1986_usb_graphic_250224_rc_sign.exe>
2. 驱动源码：<https://github.com/chuanjinpang/win10_idd_xfz1986_usb_graphic_driver_display>

支持 Windows 10 / 11。分辨率异常时可用注册表 `...\Parameters\udisp` 字符串覆盖（应急手段，正常无需）。

## 硬件前提

- P4 USB HS 口连接 PC。
- 所选面板初始化函数已完成 2 Lane MIPI DSI、三个 framebuffer 和背光初始化。
- `main.c` 已创建 I2C1 总线（AXP2101 与触摸共享）并传入 `usb_screen_start()`。
