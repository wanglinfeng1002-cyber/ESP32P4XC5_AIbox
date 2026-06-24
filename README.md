# ESP32-P4 + ESP32-C5 ESP-Hosted WiFi Host

本工程当前用于 **ESP32-P4 作为 Host，通过 SDIO 控制已烧录 ESP-Hosted-MCU Slave 2.12.9 的 ESP32-C5**，
并在 P4 侧调用 `esp_wifi_remote_*` 接口做 WiFi 扫描测试。

注意：C5 已经单独烧录 ESP-Hosted Slave 固件时，不需要再让 P4 运行 ROM SDIO 整片烧录器。
P4 启动日志里的工程名应为 `p4_hosted_wifi_scan`，不应再是 `p4_sdio_flasher`。

## 组件版本

- `espressif/esp_hosted`: `2.12.9`
- `espressif/esp_wifi_remote`: `1.6.1`
- ESP-IDF: `v5.5.4`
- C5 Slave 固件：ESP-Hosted-MCU Slave `2.12.9`

## 接线

P4 Host 侧 SDIO 默认引脚如下：

| 信号 | ESP32-P4 GPIO |
| :--- | :--- |
| C5_D0 | IO14 |
| C5_D1 | IO15 |
| C5_D2 | IO16 |
| C5_D3 | IO17 |
| C5_CLK | IO18 |
| C5_CMD | IO19 |
| C5_EN/RESET | IO54 |

C5 Slave 侧 SDIO 固定 IOMUX 引脚：

| SDIO 信号 | ESP32-C5 GPIO |
| :--- | :--- |
| D0 | GPIO8 |
| D1 | GPIO7 |
| D2 | GPIO14 |
| D3 | GPIO13 |
| CLK | GPIO9 |
| CMD | GPIO10 |

CMD 和 D0-D3 需要外接上拉，本板按外部上拉处理。

P4 默认会先把连接到 C5 BOOT/GPIO28 的 IO53 输出高电平，保证 C5 从 flash 正常启动。
由于 C5 已经单独烧录 ESP-Hosted Slave，P4 的 SDIO 初始化策略是先直接枚举 C5；
只有枚举失败时才通过 IO54 复位 C5 后再次尝试。
调试阶段已关闭 ESP-Hosted 的 Host 自动重启，SDIO 初始化失败会回到应用层重试并持续输出诊断日志。

## 构建和烧录 P4

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8;
$OutputEncoding = [System.Text.Encoding]::UTF8;
$env:IDF_TOOLS_PATH = 'C:\Espressif';
$env:IDF_PYTHON_ENV_PATH = 'C:\Espressif\python_env\idf5.5_py3.11_env';
cmd /c "`"C:\Espressif\frameworks\esp-idf-v5.5.4\export.bat`" && idf.py reconfigure build flash monitor"
```

## 运行期判断

正常启动时，P4 应能看到：

```text
Project name:     p4_hosted_wifi_scan
P4 Hosted WiFi 扫描 Host 启动，匹配 C5 ESP-Hosted 2.12.9
Identified slave [esp32c5]
Base transport is set-up, TRANSPORT_TX_ACTIVE
RPC_WRAP: Coprocessor Boot-up
```

如果继续看到 `Project name: p4_sdio_flasher` 或 `SDIO 整片烧录器启动`，
说明 P4 仍在运行旧固件，需要重新烧录当前工程。

如果看到 `sdmmc_init_ocr: send_op_cond (1) returned 0x107`，
说明 P4 已经在走 SDIO Host，但枚举阶段没有收到 C5 SDIO Slave 响应。
此时优先确认 C5 是否已经运行 ESP-Hosted-MCU Slave 2.12.9、BOOT/GPIO28 是否保持正常启动电平、
C5 EN 复位是否被释放，以及 CMD/D0-D3 上拉和 SDIO 连线是否正确。

如果 SDIO 已经识别到 `esp32c5`，但卡在：

```text
Timeout waiting for Resp for [0x118](Req_WifiStart)
Response not received for [0x118](Req_WifiStart)
```

说明 P4 和 C5 的 SDIO 基础链路已经建立，下一步要抓 C5 侧日志，
重点看 C5 的 `req_wifi_start()` / `esp_wifi_start()` 是否卡住、崩溃或没有发回 RPC 响应。

## 目录结构

- `main/main.c` —— P4 Hosted WiFi 扫描 Host 主程序。
- `main/idf_component.yml` —— ESP-Hosted 与 esp_wifi_remote 组件版本。
- `c5_hosted_slave/` —— C5 ESP-Hosted Slave 工程，当前应使用 2.12.9 固件。
- `target-firmware/`、`c5_sdio_flash_stub/`、`common/` —— 旧 SDIO 整片烧录流程保留备查，当前 Host 扫描流程不使用。
