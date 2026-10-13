# SD 卡 USB 存储桥

临时固件把板上 SD 卡接入 TinyUSB MSC，不格式化介质；SDMMC 使用 Slot 0、LDO4 和 GPIO43/44/39～42。默认启用 P4 高速 USB OTG 端口，USB-JTAG 调试串口独立保留。

本卡在连续 CMD25 多块写入约 430 KiB 后超时，状态停留在接收阶段，降低时钟也不能解决。应用拥有介质时，通过 ESP-IDF 6.1 的公开 FatFs diskio 注册 API，把写入拆成逐扇区 CMD24；读操作仍调用原生 SDMMC API。临时写卡采用 10 MHz 保守时钟。MSC 与应用切换必须串行进行，不能在主机仍写盘时调用上传命令。

主机没有接入 OTG 端口、未枚举出磁盘时，可通过 USB-JTAG 上传到 `videos` 根目录，无需拔卡。每块 4 KiB 等待应答，整文件 SHA256 同时在电脑与板上计算，并在同步写入后重新读取 SD 卡验证摘要。全部校验成功才替换目标文件，更新旧文件时通过临时备份保留回退能力。上传前把存储所有权切回应用，避免 MSC 主机与本地 FATFS 同时写入。

`tools/deploy-video.py` 按构建生成的地址完整烧录存储桥，上传素材与来源说明，再恢复播放器并验证连续三轮循环。上传失败也恢复播放器，错误保留在 `build/二次元自动部署.log`。脚本需要当前 IDF Python 环境中的 pyserial、esptool；不使用增量烧录。

构建使用根工程 `.vscode/settings.json` 指定的 ESP-IDF 6.1，运行 `idf.py -DIDF_TARGET=esp32p4 build`。主工程与临时固件拥有独立构建目录与配置，不能互相混用固件地址。
