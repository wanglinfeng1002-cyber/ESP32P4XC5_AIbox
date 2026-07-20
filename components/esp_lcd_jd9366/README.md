# ESP LCD JD9366

ESP32-P4 的 JD9366 MIPI-DSI 面板驱动，提供 2 Lane DSI 总线、800×1280 RGB565 DPI 时序和供应商初始化命令。

初始化序列移植自 `E:\ESP32P4\ESP32P4-10.1IN-JD9366` 仓库 `main` 分支，面板资料文件名为 `JD9366TC+CSTO10.1+MIPI2L(1)(2).txt`。当前适配 ESP-IDF 5.5.4；驱动使用 MIPI-DSI API，升级 IDF 时需要重新验证 DPI 时序和 DBI 命令发送。
