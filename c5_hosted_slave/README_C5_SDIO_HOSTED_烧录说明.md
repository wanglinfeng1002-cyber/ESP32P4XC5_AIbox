# ESP32-C5 ESP-Hosted SDIO 固件烧录说明

本目录来自乐鑫 `espressif/esp_hosted` 的 `slave` 示例，目标芯片已配置为 `esp32c5`，传输层为 SDIO。

## 当前构建结果

- 工程名：`network_adapter`
- 固件版本：`2.12.9`
- 目标芯片：`esp32c5`
- 传输层：`CONFIG_ESP_SDIO_HOST_INTERFACE=y`
- C5 功能：Wi-Fi + BT 协处理器
- 分区表偏移：`0xc000`
- 应用偏移：`0x20000`

## 单文件烧录

已生成合并镜像：

```text
c5_hosted_slave/build/c5_hosted_slave_merged.bin
```

烧录到 C5 时写入 `0x0`：

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8;
$OutputEncoding = [System.Text.Encoding]::UTF8;
$env:IDF_TOOLS_PATH = 'C:\Espressif';
$env:IDF_PYTHON_ENV_PATH = 'C:\Espressif\python_env\idf5.5_py3.11_env';
python C:\Espressif\frameworks\esp-idf-v5.5.4\components\esptool_py\esptool\esptool.py --chip esp32c5 -p <C5串口号> -b 460800 --before default_reset --after hard_reset --no-stub write_flash 0x0 c5_hosted_slave\build\c5_hosted_slave_merged.bin
```

## 分段烧录

也可以按 ESP-IDF 生成的原始布局分段烧录：

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8;
$OutputEncoding = [System.Text.Encoding]::UTF8;
$env:IDF_TOOLS_PATH = 'C:\Espressif';
$env:IDF_PYTHON_ENV_PATH = 'C:\Espressif\python_env\idf5.5_py3.11_env';
cd E:\ESP32P4\ESP32P4C5_AIbox\c5_hosted_slave;
cmd /c "`"C:\Espressif\frameworks\esp-idf-v5.5.4\export.bat`" && idf.py -p <C5串口号> flash monitor"
```

实际写入地址为：

```text
0x2000   build/bootloader/bootloader.bin
0xc000   build/partition_table/partition-table.bin
0x16000  build/ota_data_initial.bin
0x20000  build/network_adapter.bin
```

## 与根目录 P4 SDIO 烧录器的区别

根目录 P4 烧录器当前仍按普通三段布局写入：

```text
0x2000   bootloader.bin
0x8000   partition-table.bin
0x10000  app.bin
```

ESP-Hosted C5 固件不是这个布局，因此不要直接把本目录产物覆盖到根目录 `target-firmware/` 让当前 P4 烧录器烧录。
如果后续要让 P4 通过 SDIO 烧录这个 hosted 固件，需要把 P4 烧录器改成读取并写入四段地址。
