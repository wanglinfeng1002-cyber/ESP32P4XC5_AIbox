# 副屏主机回归测试

测试直接编译 `frame_stream.c`、`jpeg_frame.c`、`app_hid.c`、`app_assets.c` 及 framebuffer 复用规则。USB/FreeRTOS/WL 外部依赖使用可注入桩，不能代替实际 USB 枚举和硬件测试。

Windows 需要支持 x86-64 目标的 Clang 与 COFF LLD。本机使用 Android NDK Clang 和 Espressif LLD；Espressif Clang 本身只包含嵌入式目标，不能作为主机编译器。

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8;
$OutputEncoding = [System.Text.Encoding]::UTF8;
$env:PYTHONIOENCODING = 'utf-8';
python tests/run_host_tests.py --clang D:/Android/Sdk/ndk/24.0.8215888/toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe --lld C:/Espressif/tools/esp-clang/esp-19.1.2_20250312/esp-clang/bin/lld.exe
```

结果与临时 DLL 位于 `build/host_tests/`。固件构建后，用带 pyelftools 的 IDF Python 检查真实 USB 描述符：

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8;
$OutputEncoding = [System.Text.Encoding]::UTF8;
& C:/Espressif/python_env/idf5.5_py3.11_env/Scripts/python.exe tests/check_firmware.py build/p4_mipi_lcd.elf
```

检查 FS/HS Bulk 包长、HID 4ms 轮询间隔、配置总长度和复合设备 PID。该检查读取实际链接后的 ELF，避免只检查源码宏定义。
