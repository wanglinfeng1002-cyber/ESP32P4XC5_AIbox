# Sila P4C5 2.8 寸圆屏板级说明

本板型从 `sila-p4c5` 派生，保留 ESP32-P4 + ESP32-C5 Hosted Wi-Fi、ES8389、AXP2101 和 SDMMC，并替换显示与触摸部分。板型名为 `sila-p4c5-2.8in`，不会覆盖原 4 寸板配置。

## 显示与触摸

- 屏幕：ST7701，`480x480`，RGB565，2 Lane MIPI DSI。
- DSI：Lane 速率 `400 Mbps`，DPI 时钟 `20 MHz`，时序为 HBP/HSA/HFP=`40/20/40`、VBP/VSA/VFP=`30/20/30`。
- 初始化序列：移植自本仓库 `mipi_lcd` 分支已验证的 `main/st7701_2_76in_lcd.c`，对应 2.76/2.8 寸 `480x480` 圆屏模组。
- 显示方向：不旋转画面。板级初始化序列直接使用 `C7=0x00` 清除 X 轴反向位，修正人物左右反向；触摸坐标不重复镜像。
- 初始化兼容：直接创建 MIPI DPI 面板并只下发 DSI 写命令，跳过通用 ST7701 驱动的 `0x04` ID 读取，避免无读返回的 v1.3 板卡在启动时永久阻塞。
- 触摸：CST826，I2C1 地址 `0x15`，与 AXP2101 共用 SDA=GPIO28、SCL=GPIO29。
- 复位：LCD 与 CST826 共用 GPIO26。LCD 初始化后，CST826 驱动必须以 `rst_gpio_num=GPIO_NUM_NC` 接入，禁止再次输出复位脉冲导致屏幕黑屏。
- 触摸读取：当前使用轮询模式，不依赖 GPIO27 中断极性，GPIO27 保留在板级定义中供后续实机验证。

## 其余硬件

- 音频、电源和 SD 卡连接与 `sila-p4c5` 相同。
- BOOT 按键：GPIO35，低电平有效；启动阶段单击会写入强制配网标记并重启，重启后直接进入配网，避免 AP/STA 并发初始化；正常运行时单击切换对话状态。
- AXP2101：使用当前板型目录内的 `pmu_axp2101.cpp`，复用触摸 I2C1 总线进行初始化；当前实现开启 DCDC1、关闭 DCDC3/ALDO2/ALDO4，并配置充电、ADC、燃料计和周期状态监控。
- ESP32-P4 内部 LDO 通道 3 为 MIPI DSI PHY 提供 `2.5V`。
- SDMMC：CLK=43、CMD=44、D0=39、D1=40、D2=41、D3=42。

## SD 卡表情视频

- 目录：`/sdcard/mjpeg`；文件为 AVI 容器内的 MJPG 视频，当前素材参数为 `480x480`、`24fps`、`yuvj420p`。
- 基础文件：`standby.mjpeg`、`dialogue.mjpeg`、`happy.mjpeg`、`angry.mjpeg`、`surprised.mjpeg`。
- 待机状态收到 `neutral` 时播放 `standby.mjpeg`；连接、倾听和普通对话状态播放 `dialogue.mjpeg`。
- 服务器扩展情绪会归并到五个基础视频，例如 `laughing -> happy`、`sad -> angry`、`shocked -> surprised`；未知标签回退到 `dialogue`。
- 五个文件在播放器初始化时加载到 PSRAM，播放期间不反复读取 SD 卡；解码输出为 RGB565，并复制到 480x480 LVGL 画布。

## 构建

```powershell
python scripts/release.py sila-p4c5-2.8in
```

构建只验证软件链路。首次上板仍需通过串口日志、屏幕图像和触摸坐标确认初始化序列、颜色方向及触摸映射。
