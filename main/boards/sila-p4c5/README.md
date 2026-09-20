# Sila P4C5 板级说明

## 音频链路

- Codec：ES8389，I2C 控制地址为 7-bit `0x10`，驱动配置使用 Espressif 组件要求的 8-bit 写地址 `0x20`。
- I2S：P4 作为主机输出 BCLK/LRCK，ES8389 工作在从模式。
- MCLK：本板 ES8389 不接外部 MCLK，驱动设置 `use_mclk=false`，由 ES8389 使用 BCLK/LRCK 派生内部时钟。
- 采样率：输入和输出统一使用 `16000 Hz`。ES8389 组件在无 MCLK 模式下会按 BCLK/LRCK 配内部系数，当前已验证 16k 链路稳定。
- 输出：Xiaozhi 解码出的单声道 PCM 在 ES8389 驱动中复制为左右双声道，再送入 DAC。
- AEC：默认启用 Xiaozhi 设备端 AEC，ES8389 输入按 `MR` 两声道送入 AFE，左声道是麦克风，右声道是回放参考。驱动会按 ES8389 手册修正 `0x31` 的 `DAC2ADC2_MIX_ON` 位，使 DAC2 回放混入 ADC2 输出。软件延迟参考保留在代码中，但默认关闭，避免改变当前已验证的音频路径。
- 全双工策略：`Read()` 和 `Write()` 热路径不共用 `data_if_mutex_`，保持录音和播放并行，避免破坏 AEC 参考时序；`EnableInput()`、`EnableOutput()` 和 `SetOutputVolume()` 等控制路径保留互斥保护。
- 日志：默认关闭 ES8389 与 AFE 的 DEBUG 计时探针，只保留初始化和关键异常。详细的 `mic_peak`、`ref_peak`、`out_peak`、`out_writes`、`codec_read` 和 `AFE feed/fetch` 诊断保留为 DEBUG 级别，需要临时调试时再手动打开对应 tag。
- PA：`PA_CTRL` 由板级驱动直接配置和拉高/拉低，codec 组件内部不再接管 PA GPIO。

启动日志会扫描 codec I2C 总线，并打印 ES8389 是否出现在 7-bit 地址 `0x10`。

## SD 卡

- SDMMC：沿用 3.95 寸盒子板 SD 扫描器，引脚为 CLK=43、CMD=44、D0=39、D1=40、D2=41、D3=42。
- 挂载点：`/sdcard`，默认 4 线模式；板级初始化会尝试挂载并扫描目录，失败只打印警告，不阻塞系统启动。默认日志会打印关键步骤、目录扫描统计和文件/目录明细，便于串口确认 SD 卡内容。
- 电源：沿用 3.95 寸盒子板的 ESP32-P4 片上 LDO 电源控制路径，LDO 通道 ID 为 4。

## 电源管理

- PMU：AXP2101，与 GT911 共用 I2C1，总线为 SDA=GPIO28、SCL=GPIO29，7-bit 地址 `0x34`。
- IRQ：`AXP_IRQ` 接 GPIO6，按输入上拉配置；当前只做状态检测，芯片中断源初始化时清除并禁用。
- 开机电源轨：板级初始化会在屏幕和触摸之前配置 `ALDO2=1.8V`、`ALDO3=1.5V`、`ALDO4=3.3V`，对应原理图中的 C1V8、C1V5、C3V3。
- 检测接口：保留电量百分比、充电状态、电池电压、VBUS 电压、TS 电池温度和芯片温度读取接口；充电参数保持 AXP2101 默认值。初始化后每 30 秒打印一次 AXP2101 电源状态，便于串口观察。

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
