# ESP32-P4X AIBox 主板固件（C5 Hosted WiFi + 屏幕 + USB 副屏 + 板级验收）

本工程是 **ESP32-P4X（ESP32-P4 芯片 v3.x，本批板子为 v3.2）** AIBox 主板的主线固件：

- **C5 Hosted WiFi**：第一次上电时经 SDIO ROM 下载模式给空白 ESP32-C5 烧入 ESP-Hosted-MCU
  Slave 2.12.9，随后通过同一组 SDIO 引脚运行 ESP-Hosted，启动 `esp_wifi_remote_*` WiFi 扫描测试；
- **SD 卡**：与 C5 共用同一个 SDMMC Host，挂在 Slot 0；
- **显示与 USB 副屏**：默认 AXS15260D 6.2 寸 MIPI-DSI 屏，作为 Windows USB 扩展屏
  （显示 + HID 触摸 + MSC U 盘），详见 [main/usb_screen/README.md](main/usb_screen/README.md)；
- **音频**：ES8389 Codec，开机播放提示音；
- **板级验收**：SC7A20 加速度计（含 SC7_INT 中断）、AXP2101（含 AXP_IRQ 中断）日志，
  配合 [一键烧录工具](tools/P4X_OneClick_Flasher/README.md) 做量产烧录和硬件验收。

> **P4X 板实测结论（2026-09-19）**：
>
> - **SDIO 首刷可用**：C5 ROM 在 SDIO 下载模式正常应答（旧 v1.x 板因 C5 GPIO25/MTDI
>   strap 悬空而不通的问题在新板上已不存在）。
> - **必须用 1-bit 总线**：4-bit 模式下 D2/D3 读回的数据位会被置 1（400 kHz 与 10 MHz 结果
>   完全相同，与时钟无关）——ROM 模式下 CIS 的厂商/设备 ID 读成 `0x00d2/0x101f`（应为
>   `0x0092/0x1017`）而报 `INVALID_TARGET`；运行态 ESP-Hosted 则一直 `failed to read registers`。
>   切到 1-bit（只用 D0，D1 作中断线）后首刷、Hosted、WiFi 扫描全部正常。
>   **硬件需排查 P4 IO16/IO17 ↔ C5 GPIO14/GPIO13（D2/D3）** 这两根线；修好后可改回 4-bit。
> - 首刷 10 MHz 1-bit 约 6 s 刷完 1.25 MB 并逐段 MD5 校验；成功后 NVS 记指纹，之后开机跳过。
> - 旧的 U14 UART 首刷方法保留在下文，作为备用手段。

## 组件和固件版本

- ESP-IDF：`v6.1`（主控为 **ESP32-P4X**，即 ESP32-P4 芯片 v3.x；`idf_component.yml` 最低要求 v5.5.3，
  2026-10-07 起按 6.1 重新生成 `sdkconfig` 并以 6.1 构建验证）
- 当前屏幕：ST7701 2.1 寸圆屏，480×480、RGB565、2 Lane 400Mbps，无触摸；USB 副屏为 480×480，不旋转。可选面板：AXS15260D 6.2 寸（452×1280、RGB888，USB 副屏 1280×452，PPA 旋转 90°，带触摸）和 ST7701 2.8 寸（480×480，CST826 触摸）。
- USB 副屏：TinyUSB Vendor Bulk + HID 触摸回传 + MSC 驱动 U 盘（预置 Windows 扩展屏驱动）
- 音频：ES8389 Codec（I2C0 + I2S，PA 控制 IO31，开机播放提示音）
- `espressif/esp-serial-flasher`：`2.0.0`（SDIO 首刷，1-bit，默认开启）
- `espressif/esp_hosted`：`2.12.9`
- `espressif/esp_wifi_remote`：`1.6.1`
- `espressif/tinyusb`：`0.21.0~1`；`espressif/esp_codec_dev`：`~1.5.0`
- C5 Slave：ESP-Hosted-MCU `network_adapter` 2.12.9

2.8 寸参数沿用 `xiaozhi-p4c5` 分支的 `sila-p4c5-2.8in` 板卡：水平后沿/同步/前沿为 40/20/40，垂直为 30/20/30，C7=0x00 修正水平镜像。板卡不保证 DSI 读返回，因此驱动只下发初始化命令，跳过读取屏幕 ID。GPIO26 由 LCD 统一复位，CST826 复用 I2C1 GPIO28/29，20ms 轮询，不再次复位共享引脚。PHY 使用 LDO3 2500mV，时钟源自动按 P4 芯片版本选择。该实现已适配 ESP-IDF 6.1 的 DPI 色彩格式接口。

2.1 寸与 2.8 寸共用 `main/st7701_lcd.c` 的复位、背光（GPIO26/GPIO30）和 DSI/DPI 时序，由 `CONFIG_APP_PANEL_ST7701_2_1IN` 切换为 2.1 寸专用初始化序列（移植自 `mipi_lcd` 分支 `st7701_2_1in_lcd.c`）。2.1 寸无触摸，Kconfig 会自动关闭 `APP_USB_TOUCH_ENABLE`，USB 仍为含 MSC 的复合设备。

当前默认配置 `CONFIG_APP_PANEL_ST7701_2_1IN=y`，Windows 分辨率 480×480。切回 6.2 寸时选择 `CONFIG_APP_PANEL_AXS15260_6_2IN`，打开触摸，并把 Windows 分辨率改为 1280×452。AXS15260 触摸使用 I2C1 地址 0x3B、GPIO27 中断，与 SC7A20/AXP 共用板级 GPIO ISR 服务；不重复复位 GPIO26。如改为 2.8 寸，需同步选择 ST7701 并把 Windows 分辨率改为 480×480。初始化成功日志仅证明主控流程完成，画面和触摸准确性必须接屏实际确认。

板级 GPIO ISR 服务由 `main/board_gpio_isr.c` 串行安装，SC7A20 与 AXP 共用，避免重复安装和并发竞争。AXP 底层回调记录每轮 I2C 错误，状态读取或清除失败时停止生成该轮验收证据；注册 IRQ 失败会回收任务。ES8389 在 Codec 接管前先启用 I2S，并检查音量设置及 PCM 写入结果；写入失败关闭 PA 并报告错误，不输出播放完成。CST826 空闲期间连续读取失败也会上报，每五秒最多一条，防止触摸掉线被先前成功事件掩盖。


## 主控芯片：ESP32-P4X（ESP32-P4 芯片版本 v3.x）

ESP32-P4X 就是 ESP32-P4 的 v3.x 芯片版本（2026-05 发布：CPU 400 MHz、新增 Zb 位操作
扩展与 PIE 优化、ISP/PPA 增强、修复 MSPI 上电唤醒与 DMA 冲突等）。**v3.x 与 v1.x 固件
互不兼容**（存储架构调整 + 50 余处寄存器变更），把 v1.x 固件烧进 P4X 会下载失败或起不来。

本工程 `sdkconfig.defaults` 已按 P4X 配置：

```text
CONFIG_ESP32P4_SELECTS_REV_LESS_V3=n   # n = v3.x（P4X），y = v1.x
CONFIG_ESP32P4_REV_MIN_300=y           # v3.0/v3.1 都能启动（v3.0 由 IDF 自动加 MSPI 补丁）
CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400=y  # v3.x 才有 400 MHz 档
```

若要给旧的 v1.x 板子编译，改回 `CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y`、
`CONFIG_ESP32P4_REV_MIN_100=y`、`CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_360=y` 后重新构建。
GPIO 编号（含 IO53/IO54、IO14–19、IO39–44）在 v3.x 上不变；用户指南里"封装 Pin 54
由 NC 改为 VDD_HP_1"指的是封装引脚，不是 GPIO54，P4X 板子需按新参考设计供电。

**烧录工具版本要求**：本批板子是 P4 **v3.2（ECO7）**，其 ROM 存在缺陷——板子跑过一次固件后，经
USB-Serial-JTAG 复位再进下载模式时首次写 Flash 会报 `Serial data stream stopped`。esptool
**v5.3.0 / v4.12.0** 起修复。ESP-IDF 6.1 自带 esptool 5.4.0、v5.5.5 自带 4.12.0，均可用；
不要用桌面版 `flash_download_tool` 里更旧的 esptool。空白板首次烧录不会暴露此问题，容易被忽略。

## 接线和 Strap

### P4 ↔ C5 SDIO（SDMMC Slot 1）

| 信号 | ESP32-P4 | ESP32-C5 |
| :--- | :--- | :--- |
| D0 | IO14 | GPIO8 |
| D1 | IO15 | GPIO7 |
| D2 | IO16 | GPIO14 |
| D3 | IO17 | GPIO13 |
| CLK | IO18 | GPIO9 |
| CMD | IO19 | GPIO10 |
| C5_EN | IO54 | EN |
| C5_BOOT | IO53 | GPIO28 |

### P4 ↔ SD 卡（SDMMC Slot 0，片内 LDO4 供电）

| 信号 | ESP32-P4 |
| :--- | :--- |
| CLK | IO43 |
| CMD | IO44 |
| D0–D3 | IO39–IO42 |

### C5 侧 strap 现状

- GPIO26/GPIO27：10 kΩ 下拉 ✅（可压住 ROM 内部 ~45 kΩ 上拉）
- GPIO28：R11 5.1 kΩ 上拉 + P4 IO53 推挽控制 ✅
- CMD/D0–D3：51 kΩ 上拉 ✅
- GPIO25/MTDI：ROM SDIO 下载模式的采样/驱动时钟沿由它们决定（C5 数据手册 Table 3-4）。
  **旧 v1.x 板**上二者悬空，ROM 下载不通；**P4X 板**实测 ROM SDIO 首刷正常（2026-09-19）。

## 空白 C5 的首刷（备用：U14 UART）

板上 U14 排针引出 C5 的 3.3V/GND/TXD0/RXD0/EN/BOOT。步骤：

1. **按住 P4 复位不放**（P4 复位期间引脚高阻，不会抢 C5 的 BOOT/EN）；
2. U14 的 `C5_BOOT` 跳线到 GND，`C5_EN` 碰一下 GND 再松开，C5 进 UART 下载模式；
3. USB 转串口接 `C5_TXD0`/`C5_RXD0`/GND，执行：

```bash
python -m esptool --chip esp32c5 -p COMx -b 460800 write_flash 0x2000 main/c5_firmware/bootloader.bin 0xC000 main/c5_firmware/partition_table.bin 0x16000 main/c5_firmware/ota_data_initial.bin 0x20000 main/c5_firmware/network_adapter.bin
```

4. 拔掉 BOOT 跳线，整机重新上电。

四段镜像来自仓库内 `c5_hosted_slave/` 的构建产物，随 P4 固件一起内嵌
（`main/c5_firmware/`），偏移如上表命令所示。

## 启动流程（当前默认配置）

1. P4 初始化 NVS。
2. 板级外设（各项失败只报错，不阻塞后续流程）：
   - SC7A20 加速度计与 SC7_INT 中断测试（I2C0 IO7/IO8，INT1=IO32）；
   - AXP2101 只读状态与 AXP_IRQ 中断测试（I2C1 IO28/IO29，IRQ=IO6）；
   - ES8389 音频（复用 I2C0，I2S，PA=IO31），播放开机提示音。
3. 按 `CONFIG_APP_PANEL_*` 初始化屏幕并开背光；`CONFIG_APP_USB_SCREEN_MODE=y` 时启动 USB 副屏
   （触摸复用 AXP2101 所在的 I2C1 总线）。
4. `c5_sdio_flash_if_needed()`：NVS 无指纹或指纹与内嵌镜像不符时，拉低 C5 GPIO28 并复位
   C5 进 SDIO 下载模式，以 1-bit / 10 MHz 逐段烧录并 MD5 校验；失败只警告并继续，
   然后把 GPIO28 释放为高、按正常模式复位 C5。
5. 显式 `esp_hosted_init()`：复位 C5，在 Slot 1 上建立 SDIO 传输
   （40 MHz **1-bit**，D1=IO15 作中断线），识别 Slave `esp32c5`。
6. 启动远程 WiFi（STA）。WiFi 初始化或启动失败时不复位重试，只跳过 WiFi，继续第 7 步；
   仅 `esp_hosted_init()` 本身失败（SDMMC Host 控制器未创建）时 `app_main` 直接返回。
   屏幕/USB 副屏/外设测试任务始终在运行。
7. 在 Slot 0 上挂载 SD 卡（片内 LDO4 供电）并扫描文件；控制器沿用 Hosted 创建的那个，
   卸载时靠 `SDMMC_HOST_FLAG_DEINIT_ARG` 只释放 Slot 0，不影响 Slot 1 的 Hosted。
8. WiFi 就绪时创建周期 WiFi 扫描任务（默认 30 s 一次）。

ESP-Hosted 原有的自动构造初始化已在根 `CMakeLists.txt` 中关闭，由
`main.c` 显式控制初始化顺序。

## 双 Slot 共享 SDMMC：WiFi 与 SD 卡同时工作的代码详解

ESP32-P4 只有 **一个 SDMMC Host 控制器**，但它带 **两个硬件 Slot**，可以各自
连接一个设备、独立配置引脚和时钟。本工程正是利用这一点，让 C5 Hosted WiFi
和 SD 卡同时在线：

| | Slot 1（WiFi/C5） | Slot 0（SD 卡） |
| :--- | :--- | :--- |
| 引脚 | IO14–19（GPIO 矩阵） | IO39–44（专用 SDMMC 引脚） |
| 时钟 | 40 MHz 1-bit（D2/D3 有信号问题，见文首） | 40 MHz 高速（协商可回退） |
| IO 供电 | 普通 3.3V IO 域 | **片内 LDO 通道 4**（必须软件使能） |
| 初始化方 | `esp_hosted` 组件（sdkconfig 配置） | `main/sd_scanner.c` |
| 卸载策略 | 常驻不卸载 | `DEINIT_ARG`：只释放 Slot 0 |

### 1. Slot 1：ESP-Hosted 接管（配置驱动，无手写代码）

Slot 1 完全由 `esp_hosted` 组件按 `sdkconfig.defaults` 初始化：

```text
CONFIG_ESP_HOSTED_SDIO_SLOT_1=y
CONFIG_ESP_HOSTED_SDIO_1_BIT_BUS=y              # P4X 板 D2/D3 读数错误，只能 1-bit
CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_CMD_SLOT_1=19   # CLK=18 D0=14；D1=15 在 1-bit 下作中断线
CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_D1_1BIT_BUS_SLOT_1=15
CONFIG_ESP_HOSTED_SDIO_CLOCK_FREQ_KHZ=40000
CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE=54      # 开机复位 C5，host/slave 同步启动
CONFIG_ESP_HOSTED_SLAVE_RESET_ON_EVERY_HOST_BOOTUP=y
```

关键点：ESP-Hosted 自带的"自动构造初始化"已在根 `CMakeLists.txt` 关闭，
改由 `main.c` 显式调用 `esp_hosted_init()`——这样初始化顺序完全可控。
它内部会调用 `sdmmc_host_init()`（全局，只需一次）+
`sdmmc_host_init_slot(SLOT_1, ...)`，然后以 SDIO 卡协议枚举 C5。

### 2. Slot 0：SD 卡挂载（`sd_scanner_mount()`）

`main/sd_scanner.c` 中的核心配置：

```c
sdmmc_host_t host = SDMMC_HOST_DEFAULT();
host.slot = SDMMC_HOST_SLOT_0;                            // 关键1：指定 Slot 0
host.flags |= SDMMC_HOST_FLAG_DEINIT_ARG | SDMMC_HOST_FLAG_4BIT;  // 关键2：见下

sd_pwr_ctrl_ldo_config_t ldo_config = { .ldo_chan_id = 4 };       // 关键3：LDO4
sd_pwr_ctrl_new_on_chip_ldo(&ldo_config, &scanner->pwr_ctrl_handle);
host.pwr_ctrl_handle = scanner->pwr_ctrl_handle;

sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
slot_config.clk = 43; slot_config.cmd = 44;               // IO39-44
slot_config.d0 = 39; ... slot_config.d3 = 42;
esp_vfs_fat_sdmmc_mount(MOUNT_POINT, &host, &slot_config, &mount_config, &card);
```

三个关键点：

- **关键1 `slot = SLOT_0`**：与 Hosted 的 Slot 1 错开，两个设备互不占用。
- **关键2 `SDMMC_HOST_FLAG_DEINIT_ARG`**：这是双 Slot 共存的命门。
  `esp_vfs_fat_sdcard_unmount()` 默认会调用全局 `sdmmc_host_deinit()`——
  那会把整个 SDMMC 控制器关掉，**Slot 1 上的 WiFi 当场断线**。带上此标志后，
  卸载只调用 `sdmmc_host_deinit_slot(SLOT_0)`，Hosted 不受影响。
- **关键3 片内 LDO4**：P4 的 IO39–44 属于独立供电域（`SOC_SDMMC_IO_POWER_EXTERNAL`），
  引脚电源来自片内 LDO 通道 4，**不使能 LDO 这组引脚完全没电**。
  卸载或挂载失败时要用 `sd_pwr_ctrl_del_on_chip_ldo()` 对称释放
  （见 `release_sd_power_control()`）。

另外，控制器的创建参照 esp_hosted 官方示例
`managed_components/espressif__esp_hosted/examples/host_sdcard_with_hosted`
（对应 [ESP-IDF Issue 16233](https://github.com/espressif/esp-idf/issues/16233)）：
`CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE=y` 且 IDF >= 6.0 时，`sd_scanner.c` 把
`host.init`/`host.deinit` 换成空操作，控制器只由 `esp_hosted_init()` 创建，SD 卡只在其上
添加 Slot 0。与官方示例不同的是保留了 `DEINIT_ARG`：卸载时 FATFS 调用
`deinit_p` = `sdmmc_host_deinit_slot(SLOT_0)`，IDF 6.1 中它只移除 Slot 0，Slot 1 仍在时
控制器保留，因此可以反复插拔重新挂载。

### 3. 初始化顺序（`main.c` 中固定为：Hosted 在前，SD 卡在后）

```text
c5_sdio_flash_if_needed()    → 首刷器自建并全局释放 SDMMC Host（结束后控制器不存在）
esp_hosted_init()            → 全局 sdmmc_host_init() + Slot1 + 复位并枚举 C5
esp_wifi_remote_init/start() → WiFi 就绪（失败只跳过 WiFi，不影响下一步）
sd_scanner_init_and_scan()   → Slot0 + LDO4 + 挂载 FATFS + 扫描文件
```

顺序不能倒过来：SD 卡挂载依赖 Hosted 已创建的控制器；C5 首刷器的 port deinit 调用的是
全局 `sdmmc_host_deinit()`，SD 卡若先挂载会被它连带移除。SD 卡随后加入只动 Slot 0 的资源。运行期间两个 Slot
的命令由 SDMMC 驱动内部互斥锁串行调度，共享控制器带宽，功能上互不干扰。

### 4. 运行期共存与卸载

- SD 卡保持挂载（`g_scanner` 全局持有句柄），文件 API（`fopen`/`opendir` 等）
  与 WiFi 收发可并发调用。
- 需要热插拔 SD 卡时，调用 `sd_scanner_unmount()`：只释放 Slot 0 与 LDO4，
  WiFi 不断线；重新插卡后再 `sd_scanner_init_and_scan()`。
- 反例警告：任何代码路径都**不允许**在 Hosted 运行期间调用全局
  `sdmmc_host_deinit()`；`esp_hosted_deinit()` 内部的 `hosted_sdio_deinit()` 同样会调用它，
  SD 卡挂载后也不要调用。

## 构建和烧录 P4

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8;
$OutputEncoding = [System.Text.Encoding]::UTF8;
$env:IDF_TOOLS_PATH = 'C:\Espressif';
$env:IDF_PYTHON_ENV_PATH = 'C:\Espressif\python_env\idf6.1_py3.13_env';
$env:IDF_COMPONENT_STORAGE_URL = 'https://components-file.espressif.cn';
cmd /c "`"C:\Espressif\frameworks\esp-idf-v6.1\export.bat`" && idf.py build flash monitor"
```

ESP-IDF v6.1 装在 `C:\Espressif\frameworks\esp-idf-v6.1`，Python 环境为 `idf6.1_py3.13_env`；
`.vscode/settings.json` 的 `idf.currentSetup` 也指向它。`export.bat` 会优先拿 PATH 里的系统 Python，
所以上面必须显式给 `IDF_PYTHON_ENV_PATH`。

旧的 v5.5.5（`esp-idf-v5.5.5` + `idf5.5_py3.11_env`）仍保留在本机，供其他尚未迁移到 6.1 的分支使用；
本分支的 `sdkconfig` 已按 6.1 生成，不要再用 5.5.5 构建。

量产或批量烧录请用 [tools/P4X_OneClick_Flasher](tools/P4X_OneClick_Flasher/README.md)：
它从 `build/flasher_args.json` 打包固件，内置 esptool v5.4.0，并按串口日志做硬件验收。

### 构建环境注意（Windows）

- **VS Code 扩展**：扩展把 `C:\Espressif\esp_idf.json` 里的 `version` 字段原样导出为 `ESP_IDF_VERSION`，
  而 `esp_wifi_remote` 的 Kconfig 按它找 `idf_v$ESP_IDF_VERSION/Kconfig.*`，只认 `6.1` 这种 major.minor。
  若写成 `6.1.0`，Wi-Fi Remote 配置整段消失（`CONFIG_WIFI_RMT_*` 未定义报错，且 `sdkconfig` 可能被重写成
  错误目标）。保险做法：`.vscode/settings.json` 的 `idf.customExtraVars` 里加 `"ESP_IDF_VERSION": "6.1"`（当前已配置）。
- **组件仓库镜像**：若 `idf.py build` 报 `Cannot establish a connection to the component registry`
  （`components-file.espressif.com` 不通），在构建前加
  `$env:IDF_COMPONENT_STORAGE_URL = 'https://components-file.espressif.cn'`。
- **长路径**：`espressif/esp-serial-flasher` 2.0.0 的注册表压缩包混入了 CI 的 `build-*`
  产物（约 420 MB，路径最长 207 字符），解压到组件缓存或 `managed_components/` 后超过
  Windows 的 260 字符上限，会报 `FileNotFoundError ... test/target-example-src/.../*.obj`。
  正解是以管理员开启长路径后重新构建：
  `Set-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\FileSystem' -Name LongPathsEnabled -Value 1`。
  临时绕法：把该压缩包去掉所有 `build-*` 目录后解压到
  `managed_components/espressif__esp-serial-flasher/`，并写入 `.component_hash`
  （内容为 `dependencies.lock` 里该组件的 `component_hash`），组件管理器即按已安装处理。

## 板级外设测试：SC7A20 加速度计与 AXP2101 中断

两个测试都在 `app_main()` 里 NVS 之后、Hosted 之前启动，失败只报错不阻塞 WiFi；
`menuconfig` → `ESP32P4 Hosted WiFi 扫描 Host` 里可关闭或改引脚。

### SC7A20（三轴加速度计，无陀螺仪）

SC7_INT 测试已实现：原理图 U5 的 INT1（5脚）经 SC7_INT 接 P4 GPIO32，INT2 悬空，不依赖屏幕。晃动主板后停稳，再重复一次。独立 `SC7_INT` 日志记录递增事件号、GPIO ISR 或轮询来源、INT1_SRC、读取前高电平和清除后低电平；上位机要求两次不同事件号的有效闭环才通过，三轴采样通过不能替代中断引脚通过。当前板卡实测三轴高低事件全开（0x3F）会在静止时连续产生 0x55，已改为三轴高事件（0x2A），保留中断高通滤波与 256mg 阈值。

寄存器依据为[士兰 SC7A20 说明书 0.4 第12节](https://linux-chenxing.org/silan/SC7A20-SilanMicroelectronics.pdf)：CTRL2=0x01（仅中断高通，不滤掉三轴输出中的重力），CTRL3=0x40（AOI1 到 INT1），CTRL5=0x08（锁存），CTRL6=0（高有效），INT1_CFG=0x2A（三轴高事件或逻辑），THS=0x10（256mg），DURATION=1（100Hz 下约10ms）。配置逐项回读；GPIO 回调仅通知任务，任务读 INT1_SRC 并观察电平恢复。持续运动可能马上重触发，仍高只提示停稳，不直接宣告硬件故障。未触发保持未确认，轮询事件及仅低事件不能通过。此配置已构建、烧录，并确认静止时不再持续中断，运动阈值仍需实际晃动验收。

`main/sc7a20.c`：I2C0（SDA=IO7，SCL=IO8，400 kHz）上探测 0x18/0x19（SA0 决定），核对
`WHO_AM_I=0x11`，配成 100 Hz / ±2g / 高分辨率 / BDU，任务每 500 ms 打印：

```text
SC7A20: ✅ 在 0x18 找到 SC7A20，WHO_AM_I=0x11
SC7A20: X=     3 mg  Y=   -12 mg  Z=  1002 mg  |a|=1.00 g
```

板子平放时 Z≈±1000 mg、|a|≈1.00 g，翻转板子数值随之变化即为正常。寄存器布局与 LIS3DH 兼容。

### AXP2101 中断（`main/pmu_axp2101.cpp` + `components/XPowersLib`）

上位机“AXP_IRQ 引脚”验收不依赖屏幕。短按电源键后，必须捕获同轮 `来源=GPIO中断`、`IRQ 脚=0` 及随后 `清除后 AXP_IRQ=1` 才通过。固件用任务通知区分 GPIO ISR 与兜底轮询；轮询读到按键状态不证明中断线正常。旧固件没有来源字段时仅显示证据不全，需要更新固件才能执行此严格判定。

从 `dual-panel-dual-camera` 分支移植，**去掉了全部 ALDO 设压/使能代码**：本分支对 DCDC/LDO
一个寄存器都不写，开机只读一遍并打印各路开关/电压、VBUS/电池/充电状态。I2C1（SDA=IO28，
SCL=IO29），地址 0x34，`AXP_IRQ=IO6`（开漏低有效，上拉 + 下降沿触发）。

开机会先关闭全部中断源并清残留，再只使能：电源键短按/长按/按下/松开、VBUS 插入/拔出、
电池插入/拔出、充电开始/完成。ISR 只发任务通知，任务里读 INTSTS1~3 解码打印并清除。

怎么测：

1. 看到 `🔔 AXP2101 中断测试就绪：AXP_IRQ=IO6 当前电平=1` 后，**短按一下电源键**（PWRON），应打印
   `🔔 中断 #1：INTSTS=0x... → 按键按下(下降沿)、按键短按、按键松开(上升沿)` 和 `清除后 AXP_IRQ=1`；
2. 拔掉/插上 USB 供电线，应打印 `VBUS 拔出` / `VBUS 插入`（若 VBUS 走的不是 AXP 的 VBUS 脚则无此事件）；
3. 接/拔电池会有 `电池插入/拔出`、`开始充电/充电完成`。

每 5 s 打一条心跳 `⏰ 心跳：无中断，AXP_IRQ(IO6)=1`；若一直只有心跳且按键无反应：IO6 没接到 AXP 的
IRQ 脚或缺上拉；若心跳报 `AXP_IRQ 仍为低但未收到 GPIO 中断`，说明 IRQ 线被拉住了，任务会兜底读状态。
**不要长按电源键超过约 6 秒**，AXP2101 默认会直接关机。

## 正常日志

```text
🖥️ AXS15260D 6.2in屏幕初始化成功并开启背光
🔌 USB 副屏服务已就绪（PC 识别扩展屏/HID触摸/MSC U盘）
已释放 C5 BOOT/GPIO28
Identified slave [esp32c5]
Base transport is set-up, TRANSPORT_TX_ACTIVE
RPC_WRAP: Coprocessor Boot-up
P4 Hosted WiFi 已启动，C5 已响应 Req_WifiStart
✅ SD卡 Slot 0 已挂载，正在与 Hosted WiFi Slot 1 共享 SDMMC Host
扫描完成：共发现 N 个热点
```

## 失败诊断

### Hosted 起不来（runtime SDIO）

- `io_reset/0x108(CRC)`：查 CMD(IO19)/CLK(IO18)/公共地和上拉。
- `send_op_cond/0x107(超时)`：C5 没有作为 SDIO Slave 启动——确认 C5 里已烧
  Hosted Slave 固件、BOOT/GPIO28 复位时不为低、3.3V 与公共地可靠。

### ROM SDIO 首刷

- `sdmmc_init_ocr: send_op_cond (1) returned 0x107`：C5 ROM 无响应。旧 v1.x 板的根因是
  GPIO25/MTDI strap 悬空；P4X 板已不出现。
- `连接 C5 SDIO ROM 下载模式失败：目标无效(6)`：枚举成功但 CIS 里的厂商/设备 ID 对不上
  （应为 `0x0092 / 0x1017`）。P4X 板上这是 4-bit 数据线 D2/D3 读数错误造成的，
  工程已固定为 1-bit；若改回 4-bit 又出现此错，先查 D2/D3 走线。
- 需要强制重刷 C5（换片、固件损坏）时临时设 `CONFIG_P4_HOSTED_C5_FORCE_FLASH=y`，
  成功一次后改回 `n`。

排障时可用的辅助手段：接 U14 `C5_TXD0`（115200）看 ROM 第一行
`boot:0xNN (...)`，直接显示 C5 实际采样进入的启动模式；
`DOWNLOAD` 需 GPIO26/27/28 复位采样全为低（Joint Download Boot 1）。

## 目录结构

- `main/main.c`：启动总流程（外设测试、屏幕/USB 副屏、C5 首刷、Hosted、WiFi 扫描、SD 卡）。
- `main/c5_sdio_flasher.c`：C5 SDIO 首刷（1-bit / 10 MHz，NVS 指纹判重）与 BOOT 脚释放。
- `main/sd_scanner.c`：SD 卡 Slot 0 挂载与文件扫描（与 Slot 1 Hosted 共存）。
- `main/sc7a20.c`：SC7A20 加速度计探测/配置/打印与 SC7_INT 中断验收（I2C0）。
- `main/pmu_axp2101.cpp`：AXP2101 只读状态 + AXP_IRQ 中断测试（I2C1，`components/XPowersLib`）。
- `main/board_gpio_isr.c`：板级 GPIO ISR 服务统一安装（SC7A20、AXP2101、AXS15260 触摸共用）。
- `main/es8389_sound.c`：ES8389 Codec 初始化与开机提示音。
- `main/panel_select.h`：按 `CONFIG_APP_PANEL_*` 选择面板驱动与分辨率。
- `main/axs15260_lcd.c`：AXS15260D 6.2 寸屏（默认，驱动在 `components/esp_lcd_axs15260`）。
- `main/st7701_lcd.c`、`main/cst826_touch.c`：ST7701 2.1 寸（当前默认，无触摸）/2.8 寸圆屏与 CST826 触摸（2.8 寸）。
- `main/usb_screen/`：USB 副屏（Vendor Bulk 显示 + HID 触摸 + MSC U 盘），见该目录 README。
- `main/c5_firmware/`：内嵌的四段 C5 二进制（也用于 U14 UART 手动烧录）。
- `main/idf_component.yml`：官方下载器、Hosted、WiFi Remote、TinyUSB、Codec 组件版本。
- `partitions.csv`：`factory` 6 MB（内嵌 C5 镜像）+ `assets` FAT 分区（USB 副屏 U 盘内容）。
- `c5_hosted_slave/`：C5 ESP-Hosted-MCU Slave 2.12.9 完整源码工程。
- `tools/P4X_OneClick_Flasher/`：Windows 一键烧录与日志硬件验收工具（.NET 8 WPF）。
