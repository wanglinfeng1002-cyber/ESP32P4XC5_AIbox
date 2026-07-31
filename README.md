# ESP32-P4 + ESP32-C5 Hosted WiFi（方案A：UART 首刷 + SDIO 运行）

本工程让 **ESP32-P4 作为 Host**，通过 SDIO 连接运行 ESP-Hosted-MCU Slave 2.12.9
的 ESP32-C5，启动 `esp_wifi_remote_*` WiFi 扫描测试，并在同一 SDMMC Host 的
Slot 0 上挂载 SD 卡。

> **方案A 说明（2026-07-31 定案）**：本板曾计划由 P4 经 SDIO ROM 下载模式给空白
> C5 首刷固件（基于 esp-serial-flasher 的实验性 SDIO 接口）。实测结论：
> **runtime SDIO（40 MHz 4-bit）完全正常，但 ROM SDIO 下载模式不通**，
> 根因是本板 C5 的 **GPIO25/MTDI（SDIO 采样/驱动时钟沿 strap）悬空**——
> runtime Slave 固件用软件配置时序不受影响，ROM 下载模式却依赖这两个 strap。
> 因此当前采用方案A：
>
> - **空白 C5**：经 U14 排针用 UART 烧录底固件（见下文）；
> - **固件升级**：走 ESP-Hosted 的 Slave OTA（P4 通过 SDIO RPC 推送）；
> - **SDIO 首刷代码完整保留**，`CONFIG_P4_HOSTED_C5_FIRST_FLASH_ENABLE` 默认
>   关闭；硬件改版把 GPIO25/MTDI 加固定电阻后可重新打开。

## 组件和固件版本

- ESP-IDF：`v5.5.4`
- `espressif/esp-serial-flasher`：`2.0.0`（首刷路径，默认关闭）
- `espressif/esp_hosted`：`2.12.9`
- `espressif/esp_wifi_remote`：`1.6.1`
- C5 Slave：ESP-Hosted-MCU `network_adapter` 2.12.9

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

### C5 侧 strap 现状（本板实测）

- GPIO26/GPIO27：10 kΩ 下拉 ✅（可压住 ROM 内部 ~45 kΩ 上拉）
- GPIO28：R11 5.1 kΩ 上拉 + P4 IO53 推挽控制 ✅
- CMD/D0–D3：51 kΩ 上拉 ✅
- **GPIO25/MTDI：悬空 ❌**——ROM SDIO 下载模式的采样/驱动时钟沿由它们决定
  （C5 数据手册 Table 3-4），悬空导致 ROM 下载不通。**硬件改版需加固定电阻。**

## 空白 C5 的首刷（U14 UART）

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
2. `c5_sdio_flash_if_needed()`：首刷已关闭，仅把 C5 BOOT/GPIO28 释放为高。
   （若手动打开首刷，失败也只警告并继续，不再堵死启动。）
3. 显式 `esp_hosted_init()`：复位 C5，在 Slot 1 上建立 SDIO 传输
   （40 MHz 4-bit），识别 Slave `esp32c5`。
4. 启动远程 WiFi（STA），创建周期扫描任务。
5. 在 Slot 0 上挂载 SD 卡（片内 LDO4 供电）并扫描文件；卸载时靠
   `SDMMC_HOST_FLAG_DEINIT_ARG` 只释放 Slot 0，不影响 Slot 1 的 Hosted。

ESP-Hosted 原有的自动构造初始化已在根 `CMakeLists.txt` 中关闭，由
`main.c` 显式控制初始化顺序。

## 双 Slot 共享 SDMMC：WiFi 与 SD 卡同时工作的代码详解

ESP32-P4 只有 **一个 SDMMC Host 控制器**，但它带 **两个硬件 Slot**，可以各自
连接一个设备、独立配置引脚和时钟。本工程正是利用这一点，让 C5 Hosted WiFi
和 SD 卡同时在线：

| | Slot 1（WiFi/C5） | Slot 0（SD 卡） |
| :--- | :--- | :--- |
| 引脚 | IO14–19（GPIO 矩阵） | IO39–44（专用 SDMMC 引脚） |
| 时钟 | 40 MHz 4-bit | 40 MHz 高速（协商可回退） |
| IO 供电 | 普通 3.3V IO 域 | **片内 LDO 通道 4**（必须软件使能） |
| 初始化方 | `esp_hosted` 组件（sdkconfig 配置） | `main/sd_scanner.c` |
| 卸载策略 | 常驻不卸载 | `DEINIT_ARG`：只释放 Slot 0 |

### 1. Slot 1：ESP-Hosted 接管（配置驱动，无手写代码）

Slot 1 完全由 `esp_hosted` 组件按 `sdkconfig.defaults` 初始化：

```text
CONFIG_ESP_HOSTED_SDIO_SLOT_1=y
CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_CMD_SLOT_1=19   # CLK=18 D0=14 D1=15 D2=16 D3=17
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

另外，`esp_vfs_fat_sdmmc_mount()` 内部也会调 `sdmmc_host_init()`；由于 Hosted
已经初始化过，它返回 `ESP_ERR_INVALID_STATE`，VFS 层将其视为"已就绪"继续走
Slot 初始化——所以两边不需要谁给谁让路。

### 3. 初始化顺序（`main.c` 中固定为：Hosted 在前，SD 卡在后）

```text
esp_hosted_init()            → 全局 sdmmc_host_init() + Slot1 + 复位并枚举 C5
esp_wifi_remote_init/start() → WiFi 就绪
sd_scanner_init_and_scan()   → Slot0 + LDO4 + 挂载 FATFS + 扫描文件
```

顺序不能倒过来：Hosted 启动时会硬复位 C5 并建立传输，放在最前保证
SDIO 链路最先就绪；SD 卡随后加入只动 Slot 0 的资源。运行期间两个 Slot
的命令由 SDMMC 驱动内部互斥锁串行调度，共享控制器带宽，功能上互不干扰。

### 4. 运行期共存与卸载

- SD 卡保持挂载（`g_scanner` 全局持有句柄），文件 API（`fopen`/`opendir` 等）
  与 WiFi 收发可并发调用。
- 需要热插拔 SD 卡时，调用 `sd_scanner_unmount()`：只释放 Slot 0 与 LDO4，
  WiFi 不断线；重新插卡后再 `sd_scanner_init_and_scan()`。
- 反例警告：任何代码路径都**不允许**在 Hosted 运行期间调用全局
  `sdmmc_host_deinit()`。

## 构建和烧录 P4

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8;
$OutputEncoding = [System.Text.Encoding]::UTF8;
$env:IDF_TOOLS_PATH = 'C:\Espressif';
$env:IDF_PYTHON_ENV_PATH = 'C:\Espressif\python_env\idf5.5_py3.11_env';
cmd /c "`"C:\Espressif\frameworks\esp-idf-v5.5.4\export.bat`" && idf.py build flash monitor"
```

## 正常日志

```text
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

### ROM SDIO 首刷（仅在手动打开 `P4_HOSTED_C5_FIRST_FLASH_ENABLE` 时）

`sdmmc_init_ocr: send_op_cond (1) returned 0x107` 表示 C5 ROM 无响应。
本板已实测定位：连线全部正常（runtime 40 MHz 可通），问题是 GPIO25/MTDI
strap 悬空导致 ROM SDIO 时序未定义。在硬件固定这两个 strap 之前，
请勿在本板上启用 SDIO 首刷，改用 U14 UART 烧录。

排障时可用的辅助手段：接 U14 `C5_TXD0`（115200）看 ROM 第一行
`boot:0xNN (...)`，直接显示 C5 实际采样进入的启动模式；
`DOWNLOAD` 需 GPIO26/27/28 复位采样全为低（Joint Download Boot 1）。

## 目录结构

- `main/main.c`：Hosted 启动、WiFi 扫描、SD 卡挂载总流程。
- `main/c5_sdio_flasher.c`：C5 SDIO 首刷（默认关闭，硬件改版后可复用）
  与 BOOT 脚释放。
- `main/sd_scanner.c`：SD 卡 Slot 0 挂载与文件扫描（与 Slot 1 Hosted 共存）。
- `main/c5_firmware/`：内嵌的四段 C5 二进制（也用于 U14 UART 手动烧录）。
- `main/idf_component.yml`：官方下载器、Hosted 和 WiFi Remote 组件版本。
- `c5_hosted_slave/`：C5 ESP-Hosted-MCU Slave 2.12.9 完整源码工程。
