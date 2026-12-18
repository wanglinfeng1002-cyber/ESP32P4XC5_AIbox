**简体中文** | [English](README_EN.md)

# ESP32-P4 双屏双摄视频直显 Demo

Sila P4+C5 AIbox 的 MIPI-DSI 屏 + MIPI-CSI 摄像头视频直显工程。**两块屏、两颗摄像头，四种组合都支持**：屏幕由 menuconfig 编译期选择，摄像头由 SCCB 地址运行期自动认板，连供电电压也跟着摄像头型号自动切换。

视频热路径绕开 LVGL：

```text
摄像头 MIPI CSI -> esp_video(ISP) -> PPA 裁切缩放 -> DSI panel framebuffer
```

避开「相机帧 → LVGL image → LVGL 渲染 → DSI」的多级拷贝，性能对齐 ESP-IDF 官方 `camera/mipi_isp_dsi` 与 `ppa/ppa_dsi` 示例。

## 支持的硬件组合

| 面板 | 分辨率 | 选择方式 |
| :--- | :--- | :--- |
| ST7703 4.0 寸方屏 | 720×720 | menuconfig，默认（当前 P4X 板，配 OV2710） |
| ST7701 2.76 寸圆屏 | 480×480 | menuconfig |

| 摄像头 | SCCB 地址 | 传感器模式 | 选择方式 |
| :--- | :--- | :--- | :--- |
| SC2336 | 0x30 | RAW10 1920×1080 30fps | 自动探测 |
| OV2710 | 0x36 | RAW10 1280×720 25fps | 自动探测 |

两个摄像头驱动都编进固件，地址不冲突，**换模组直接换，不用改配置也不用重烧**。

## 怎么切换

### 屏幕（需重新编译烧录）

```bash
idf.py menuconfig
```

`Display Panel Selection` → `LCD panel model` 里选，然后 `idf.py build flash`。不需要 `fullclean`——两块屏的驱动在 `main/CMakeLists.txt` 里是显式列出的，不是 `file(GLOB)`。

想改默认值（`fullclean` 后仍生效），改 `sdkconfig.defaults`。

启动日志确认：

```text
I (xxx) lcd_panel: 选中面板：ST7703-4in（720x720）
```

### 摄像头（插上即可）

不用做任何操作。启动日志会显示认到了谁：

```text
I (xxx) CamPreview: SCCB 认板结果：SC2336，切换供电 ALDO3=2800mV ALDO4=2800mV
I (xxx) sc2336: Detected Camera sensor PID=0xcb3a
```

## 摄像头供电：两段上电

两颗摄像头的 ALDO3/ALDO4 需求不同**且方向相反**——换型号时一路要升、一路要降，不存在取中间值凑合的可能：

| 电源轨 | 板级网络 | OV2710 | SC2336 | 探测阶段 |
| :--- | :--- | :--- | :--- | :--- |
| ALDO2 | C1V8 | 1.8V | 1.8V | 1.8V |
| ALDO3 | C1V5 | **1.5V** | **2.8V** | 1.5V |
| ALDO4 | C3V3 | **3.3V** | **2.8V** | 2.8V |

死结在于：**必须先上电才能探测型号，而给多少电又取决于型号**。先按任一型号上电都可能过压——2.8V 打在 OV2710 的 1.5V DVDD 上接近 90% 过压。

所以分两段：

1. `axp2101_init()` 只给**逐路最小值**（ALDO3=1.5V、ALDO4=2.8V）。欠压只会不工作，过压才损伤器件；而 SCCB 的 IO 供电走 ALDO2=1.8V，是正确值，所以这个状态下地址照样应答。
2. `apply_camera_power_by_probe()` 在这个安全点探 0x36/0x30 认板，再调到该型号标称值。

四种探测结果：

| 结果 | 动作 |
| :--- | :--- |
| 只有 0x36 应答 | 切 OV2710：1.5V / 3.3V |
| 只有 0x30 应答 | 切 SC2336：2.8V / 2.8V |
| 两个都应答 | **不切换**，保持欠压并告警（地址冲突时猜错会烧片子） |
| 都不应答 | 按 menuconfig 兜底型号切换并告警 |

兜底型号在 `Camera Preview Configuration` → `Camera model to assume if SCCB probe finds nothing`，默认 OV2710。这个选项**只**影响探测失败的情况，选错也不会损坏器件。

> ⚠️ OV2710 的 1.5V/3.3V 是从历史配置反推的（当时注释只写了网络名 C1V5/C3V3），不是查数据手册得来。建议对着原理图核实。

## 裁切与缩放

按面板宽高比在源图里取**能容纳的最大区域**，再缩放到面板尺寸，视野始终最大化。

这里有个 PPA 硬约束：**缩放系数只能取 1/16 的整数倍**（寄存器是「整数部分 + 小数部分/16」）。1080→720 需要 0.6667，落在 10/16 和 11/16 之间，取 11/16 会算出 742 > 720，驱动直接报 `scale does not fit in the out pic` 拒绝。

所以是反向推导：先在 1/16 网格上从「刚好覆盖面板」的最小系数往上找，取第一个能整除面板尺寸的，再由它倒推裁切区。系数越小视野越广，从小往大找就是视野最大且无黑边的解。

| 面板 | 摄像头 | 系数 | 裁切区 | 说明 |
| :--- | :--- | :--- | :--- | :--- |
| 720×720 | 1920×1080 | 0.75 | 960×960 | 超采样，噪点更少 |
| 720×720 | 1280×720 | 1.00 | 720×720 | 1:1 硬件拷贝 |
| 480×480 | 1920×1080 | 0.50 | 960×960 | 超采样 |
| 480×480 | 1280×720 | 0.75 | 640×640 | 超采样 |

裁切起点取偶，避免拜耳相位错位导致边缘偏色。

## 组成

| 文件 | 作用 |
| :--- | :--- |
| `main/main.c` | 入口；PMU 两段上电、SCCB 认板、面板初始化、PPA 到 DSI framebuffer 直显 |
| `main/lcd_panel.h` | 面板描述表 `lcd_panel_desc_t`（名字 + 分辨率 + init + 背光） |
| `main/lcd_panel_select.c` | 按 menuconfig 返回选中的面板描述符 |
| `main/st7703_lcd.c/.h` | ST7703 720×720，2 lane 480Mbps，DPI 46MHz |
| `main/st7701_lcd.c/.h` | ST7701 480×480，2 lane 400Mbps，DPI 20MHz |
| `main/app_video.c/.h` | 基于 `esp_video` / V4L2 的打开、格式设置、缓冲申请、取帧、帧率日志 |
| `main/boards/sila-p4c5/pmu_axp2101.cpp/.h` | AXP2101 电源；探测电压 + `axp2101_set_camera_rails()` 调压 |
| `main/lvgl_demo.c/.h` | LVGL + GT911 接入，供后续叠加触摸 UI；视频热路径不经过它 |
| `components/XPowersLib` | AXP2101 驱动依赖 |

### 加一块新屏

1. 写 `xxx_lcd.c`，导出一个 `lcd_panel_desc_t`
2. `lcd_panel.h` 加 `extern` 声明，`lcd_panel_select.c` 加一个分支
3. `main/CMakeLists.txt` 加源文件，`Kconfig.projbuild` 加选项
4. 若新屏分辨率超过 720×720，同步改 `lcd_panel.h` 的 `LCD_PANEL_MAX_*`

### 加一颗新摄像头

1. `config.h` 加一组 `PMU_CAM_xxx_ALDO3/4_MV` 和 `CAM_SCCB_ADDR_xxx`
2. **重算 `PMU_CAM_PROBE_*`**（三者逐路取最小）
3. `apply_camera_power_by_probe()` 加一个分支
4. menuconfig 勾上对应的 `CONFIG_CAMERA_xxx` 驱动

## 引脚

| 信号 | P4 GPIO |
| :--- | :--- |
| LCD_RST | IO26 |
| LCD_BL（高电平点亮） | IO30 |
| 摄像头 SCCB SCL | IO8 |
| 摄像头 SCCB SDA | IO7 |
| AXP2101 / GT911 I2C SCL | IO29 |
| AXP2101 / GT911 I2C SDA | IO28 |
| GT911 INT | IO27 |
| GT911 RST | 无（NC） |
| AXP2101 IRQ | IO6（低有效） |

MIPI DSI 与 MIPI CSI 的数据/时钟走 ESP32-P4 专用 PHY 引脚，不是普通 GPIO。

DSI PHY 电源用芯片内部 LDO 通道 3，2500mV，由面板驱动申请。

## 关键配置

主要在 `sdkconfig.defaults`：

- ESP32-P4X（芯片 v3.x，需 ESP-IDF ≥ v5.5.3）：`CONFIG_ESP32P4_SELECTS_REV_LESS_V3=n`、`CONFIG_ESP32P4_REV_MIN_300=y`、CPU 400 MHz；
  v3.x 与 v1.x 固件互不兼容，旧 v1.x 板改回 `=y / REV_MIN_100 / 360 MHz`。
  另外 v3.x 的 DSI PHY PLL 参考源不再有 PLL_F20M，旧宏 `MIPI_DSI_PHY_CLK_SRC_DEFAULT` 会让
  `esp_lcd_new_dsi_bus` 直接 abort，两块屏的 `phy_clk_src` 已改为 `0`（按芯片版本自动选）
- PSRAM：HEX / 200MHz，供 DSI framebuffer 和摄像头缓冲
- Flash 16MB，分区表 `partitions.csv`，factory 8MB
- `esp_video` 用 `^2.4.1`：1.3.1 在 P4 v3.x 上启动 ISP 时报 `ISP_AWB: subwindow exceeds window range`
  （AWB 参数结构未清零，v3.x 新增的 subwindow 字段是垃圾值，v1.x 芯片会忽略该字段），
  上游 2.2.0 修复；2.x 同时带上 esp_ipa 自动算法，应用层 V4L2 调用不用改
- 摄像头驱动：`CONFIG_CAMERA_SC2336=y` + `CONFIG_CAMERA_OV2710=y`（都编入，靠探测认板）
- SC2336 模式：`RAW10_1920X1080_30FPS`（index 5）
- SC2336 增益：`CONFIG_CAMERA_SC2336_ANA_GAIN_PRIORITY=y`
- SCCB：I2C0，SDA=IO7，SCL=IO8
- 视频输出：RGB565
- 帧率日志：`CONFIG_EXAMPLE_ENABLE_PRINT_FPS_RATE_VALUE=y`

### 画质相关的两个选择

**RAW10 而非 RAW8**：Kconfig 对 SC2336 默认给 RAW8，只有 256 级量化，暗部层次丢 2 bit，AE 和伽马的腾挪余量也小得多，表现就是整体偏暗、暗部糊。RAW10 有 1024 级。

**模拟增益优先而非数字增益优先**：Kconfig 默认 `DIG_GAIN_PRIORITY`，缺光时先加数字增益——那是 ADC **之后**的乘法，信噪比不变、只把噪声一起放大，经 ISP 降噪后发糊。模拟增益加在 ADC 之前，信噪比更好。

**1080p 全阵列而非 720p**：SC2336 的 720p 模式（寄存器 0x3200-0x320b）实际是从 1920×1080 阵列里取 1312×728 的窗口，视野损失明显。用全阵列再由 PPA 缩到面板尺寸，既拿回视野又有超采样降噪。代价是 PSRAM（单缓冲 4MB × 3）和 CSI/ISP 带宽——**若帧率掉到 30fps 以下**，把 `CONFIG_CAMERA_SC2336_MIPI_IF_FORMAT_INDEX_DEFAULT` 改回 `0`（RAW10 720p30）即可退回。

曝光、白平衡、伽马、锐化目前全由 esp_video 的 ISP 流水线控制器 + IPA 自动完成，应用层不介入。需要手动微调可用 `V4L2_CID_USER_ESP_ISP_SHARPEN` / `_GAMMA` / `_CCM` / `_BF`。

## 构建

```powershell
cd E:\ESP32P4\ESP32P4C5_AIbox
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
$env:IDF_TOOLS_PATH = 'C:\Espressif'
$env:IDF_PYTHON_ENV_PATH = 'C:\Espressif\python_env\idf5.5_py3.11_env'
cmd /c '"C:\Espressif\frameworks\esp-idf-v5.5.5\export.bat" && idf.py build'
```

成功标志是 `Project build complete.`。烧录用 `idf.py -p <串口> flash monitor`，或 `build/flash_args`。

## 正常启动日志

```text
I (xxx) PMU: ⚡ AXP2101 摄像头探测电压已就绪：ALDO2=1800mV ALDO3=1500mV ALDO4=2800mV（安全欠压，待认板后调整）
I (xxx) CamPreview: SCCB I2C 总线已创建：I2C0 SDA=GPIO7 SCL=GPIO8
I (xxx) CamPreview: SCCB 认板结果：SC2336，切换供电 ALDO3=2800mV ALDO4=2800mV
I (xxx) PMU: ⚡ 摄像头电源已切到标称值：ALDO3=2800mV ALDO4=2800mV
I (xxx) lcd_panel: 选中面板：ST7703-4in（720x720）
I (xxx) st7703_lcd: ST7703 MIPI LCD 初始化完成（720x720, RGB565）
I (xxx) sc2336: Detected Camera sensor PID=0xcb3a
I (xxx) AppVideo: 摄像头格式：1920x1080 fmt=0x50424752 stride=3840 size=4147200
I (xxx) CamPreview: DSI 双 framebuffer 已接入视频直刷：fb0=0x... fb1=0x...
I (xxx) CamPreview: PPA 直显就绪：面板=ST7703-4in src=1920x1080 crop=(480,60 960x960) scale=0.75x0.75 out=720x720 panel_fb=是
I (xxx) AppVideo: 摄像头预览帧率：30.0 fps
```

`panel_fb=是` 表示 PPA 输出直接落在 DSI framebuffer 上，显示路径没有额外拷贝。

## 排障

### 背光亮但屏幕全黑

**先怀疑屏型选错了**。往错误型号的面板发初始化序列时，DSI 层面命令收发全部正常（`esp_lcd_panel_io_tx_param` 返回 `ESP_OK`，`draw_bitmap` 也成功，甚至面板 ID 都能读回），但面板永不出图——日志里看不出任何异常。

打开面板自检定位：把 `main/main.c` 的 `PANEL_COLOR_TEST_ENABLE` 改成 `1`，重烧。开机会先刷红→绿→蓝→白各 1.5 秒：

- 四色正常切换 → 面板和 DSI 都对，问题在视频通路
- 全程黑屏 → 屏型选错，或该屏驱动本身不对

### 认到摄像头但 `摄像头视频流启动失败`

日志里紧跟 `ISP_AWB: ... subwindow exceeds window range` / `failed to start ISP pipeline`：
是 esp_video 1.x 与 P4 v3.x 的兼容 bug，确认 `main/idf_component.yml` 里 `esp_video` ≥ 2.2.0
并重新 `idf.py build`（组件版本变化会自动重新解析依赖）。

### 找不到摄像头

日志出现 `SCCB 上 0x36/0x30 均无应答`：

1. 摄像头排线是否插好
2. 用万用表确认 ALDO2/3/4 是否真的输出（日志里的电压是回读寄存器，不代表实际输出）
3. 该型号在探测电压（ALDO3=1.5V）下可能不应答——此时会按兜底型号供电后交由 `esp_video` 重新探测

### 画面偏暗或发糊

按上面「画质相关的两个选择」逐项核对 sdkconfig：RAW10、模拟增益优先、传感器模式。

## 优化依据

对齐 ESP-IDF 官方示例：

- `examples/peripherals/camera/mipi_isp_dsi`：相机/ISP 输出直接绑定显示 framebuffer
- `examples/peripherals/ppa/ppa_dsi`：PPA 处理后直接 `esp_lcd_panel_draw_bitmap()` 输出到 DSI

因此视频热路径不使用 LVGL image 控件。后续如需触摸按钮、状态栏或拍照 UI，建议把 LVGL 作为低频 UI 层，视频画面仍保持 DSI framebuffer 直显。
