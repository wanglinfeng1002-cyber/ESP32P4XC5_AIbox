# Sila P4C5 2.8 寸圆屏板级说明

本板型从 `sila-p4c5` 派生，保留 ESP32-P4 + ESP32-C5 Hosted Wi-Fi、ES8389、AXP2101 和 SDMMC，只替换显示与触摸部分。板型名为 `sila-p4c5-2.8in`，不会覆盖原 4 寸板配置。

## 显示与触摸

- 屏幕：ST7701，`480x480`，RGB565，2 Lane MIPI DSI。
- DSI：Lane 速率 `400 Mbps`，DPI 时钟 `20 MHz`，时序为 HBP/HSA/HFP=`40/20/40`、VBP/VSA/VFP=`30/20/30`。
- 初始化序列：移植自本仓库 `mipi_lcd` 分支已验证的 `main/st7701_2_76in_lcd.c`，对应 2.76/2.8 寸 `480x480` 圆屏模组。
- 触摸：CST826，I2C1 地址 `0x15`，与 AXP2101 共用 SDA=GPIO28、SCL=GPIO29。
- 复位：LCD 与 CST826 共用 GPIO26。LCD 初始化后，CST826 驱动必须以 `rst_gpio_num=GPIO_NUM_NC` 接入，禁止再次输出复位脉冲导致屏幕黑屏。
- 触摸读取：当前使用轮询模式，不依赖 GPIO27 中断极性，GPIO27 保留在板级定义中供后续实机验证。

## 其余硬件

- 音频、电源和 SD 卡连接与 `sila-p4c5` 相同。
- AXP2101 初始化以后使能 `ALDO2=1.8V`、`ALDO3=1.5V`、`ALDO4=3.3V`。
- ESP32-P4 内部 LDO 通道 3 为 MIPI DSI PHY 提供 `2.5V`。
- SDMMC：CLK=43、CMD=44、D0=39、D1=40、D2=41、D3=42。

## 构建

```powershell
python scripts/release.py sila-p4c5-2.8in
```

构建只验证软件链路。首次上板仍需通过串口日志、屏幕图像和触摸坐标确认初始化序列、颜色方向及触摸映射。
