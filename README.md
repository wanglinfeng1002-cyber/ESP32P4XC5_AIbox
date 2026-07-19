# ESP32-P4 给 ESP32-C5 首次烧录并启动 Hosted WiFi

本工程让 **ESP32-P4 作为 Host**，先通过 SDIO 给空白 ESP32-C5 烧录
ESP-Hosted-MCU Slave 2.12.9，再释放同一组 SDIO 资源并启动
`esp_wifi_remote_*` WiFi 扫描测试。

首次烧录基于 Espressif 官方
[`esp-serial-flasher` 2.0.0](https://components.espressif.com/components/espressif/esp-serial-flasher/versions/2.0.0/readme)
的 SDIO 下载能力。该接口目前属于实验功能，但官方已支持 ESP32-P4 Host 和 ESP32-C5 Target。

## 组件和固件版本

- ESP-IDF：`v5.5.4`
- `espressif/esp-serial-flasher`：`2.0.0`
- `espressif/esp_hosted`：`2.12.9`
- `espressif/esp_wifi_remote`：`1.6.1`
- C5 Slave：ESP-Hosted-MCU `network_adapter` 2.12.9

P4 固件内嵌以下四段 C5 镜像：

| 镜像 | C5 Flash 偏移 | 当前长度 |
| :--- | :--- | ---: |
| `bootloader.bin` | `0x2000` | 23952 字节 |
| `partition_table.bin` | `0xC000` | 3072 字节 |
| `ota_data_initial.bin` | `0x16000` | 8192 字节 |
| `network_adapter.bin` | `0x20000` | 1253552 字节 |

四段镜像均来自仓库内 `c5_hosted_slave/` 的当前源码构建产物。P4 会逐段擦除、分块写入，
并在每一段结束时执行 MD5 校验。只有四段全部通过后，才在 P4 的 NVS 中保存固件组合指纹。

## 接线和 Strap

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

还必须满足：

- P4 与 C5 共用 3.3 V 逻辑电平和公共地。
- C5 GPIO26、GPIO27 各接外部下拉；GPIO28 由 P4 IO53 控制。
- 进入首次 SDIO 下载模式时，C5 复位采样的 GPIO26、GPIO27、GPIO28 必须全部为低。
- CMD 和 D0-D3 需要上拉。官方建议一般为 10 kΩ～47 kΩ；本板 51 kΩ 偏弱，首次联调已将烧录时钟降到 10 MHz。
- CLK 通常不需要上拉；如果板上已装 51 kΩ 上拉，先保留做低速联调，出现 CRC 或高速不稳定时再调整。

## 启动流程

1. P4 初始化 NVS，读取 `c5_flasher/fw_marker`。
2. 标记不存在或与内嵌镜像指纹不一致时，P4 拉低 C5 GPIO28，并通过 EN 复位 C5进入 SDIO Joint Download Mode。
3. P4 连接 C5 ROM，自动装载 SDIO Flasher Stub。
4. 按四个实际偏移分块写入并逐段执行 MD5 校验。
5. 全部成功后记录 NVS 标记，释放 SDMMC Host，把 GPIO28 拉高并正常复位 C5。
6. P4 显式启动 ESP-Hosted，重新初始化同一组 SDIO 引脚，再启动远程 WiFi 扫描。
7. 后续启动如固件指纹未变化，将跳过烧录，直接进入 Hosted。

ESP-Hosted 原有的自动构造初始化已在根 `CMakeLists.txt` 中关闭，避免它在首次烧录前抢占
SDMMC Host；烧录函数退出时也会完整反初始化下载端口。

## 构建和烧录 P4

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8;
$OutputEncoding = [System.Text.Encoding]::UTF8;
$env:IDF_TOOLS_PATH = 'C:\Espressif';
$env:IDF_PYTHON_ENV_PATH = 'C:\Espressif\python_env\idf5.5_py3.11_env';
cmd /c "`"C:\Espressif\frameworks\esp-idf-v5.5.4\export.bat`" && idf.py build flash monitor"
```

只需通过串口烧录 P4。空白 C5 会在 P4 第一次启动时自动经 SDIO 接收内嵌固件。

## 正常日志

空白 C5 的第一次启动应依次看到：

```text
准备通过 SDIO 烧录 C5
已连接 ESP32-C5
开始烧录 bootloader
bootloader 烧录及 MD5 校验完成
partition_table 烧录及 MD5 校验完成
ota_data_initial 烧录及 MD5 校验完成
network_adapter 烧录及 MD5 校验完成
C5 四段固件全部烧录并校验完成
C5 首次固件烧录成功，开始切换到 ESP-Hosted SDIO Host
```

后续启动应看到：

```text
C5 已烧录当前内嵌固件，跳过首次烧录
Identified slave [esp32c5]
Base transport is set-up, TRANSPORT_TX_ACTIVE
RPC_WRAP: Coprocessor Boot-up
```

## 失败诊断

如果首次烧录仍出现：

```text
sdmmc_init_ocr: send_op_cond (1) returned 0x107
```

表示 P4 发出 SDIO 枚举命令后没有收到 C5 ROM 响应。此时按顺序确认：

1. 用示波器或逻辑分析仪确认 EN 先低后高，复位采样期间 C5 GPIO26/27/28 都是低电平。
2. 确认 C5 3.3 V 稳定、公共地可靠。
3. 确认 P4 IO14～19 与 C5 固定 SDIO IOMUX 引脚没有交叉或断路。
4. 确认 CMD、D0～D3 确实被上拉；若 51 kΩ 边沿过慢，改为 10 kΩ～47 kΩ。
5. 同时抓 C5 UART0 日志，确认 ROM 是否进入 Joint Download Mode。

首次烧录失败不会写 NVS 标记，也不会继续启动 Hosted；修好硬件后重新上电会自动重试。

如需更换 C5 或强制恢复固件，可临时设置：

```text
CONFIG_P4_HOSTED_C5_FORCE_FLASH=y
```

成功烧录一次后应恢复为 `n`，避免每次上电都擦写 C5 Flash。

## 目录结构

- `main/main.c`：P4 首次烧录、Hosted 启动和 WiFi 扫描总流程。
- `main/c5_sdio_flasher.c`：C5 SDIO 下载、分段写入、MD5 校验和 NVS 标记。
- `main/c5_firmware/`：嵌入 P4 固件的四段 C5 二进制。
- `main/idf_component.yml`：官方下载器、Hosted 和 WiFi Remote 组件版本。
- `c5_hosted_slave/`：C5 ESP-Hosted-MCU Slave 2.12.9 完整源码工程。
