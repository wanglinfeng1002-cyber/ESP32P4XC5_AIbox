Sila Codex Pet macOS 上位机

系统要求：
- macOS
- Python 3.10 或更新版本，并包含 tkinter
- 首次安装依赖时需要联网
- 已安装并登录 Codex Desktop

安装方法：
1. 双击 install.command。
2. 如果 macOS 阻止直接运行，请右键选择“打开”；也可以在终端执行：
   chmod +x install.command
   ./install.command
3. 脚本会把上位机复制到 ~/.codex_pet_host/macos，创建独立虚拟环境，
   安装 pyserial，然后打开一键部署窗口。

说明：
- Codex Pet 模式使用 macOS 自带的 USB CDC/MSC 驱动，无需安装 Windows INF。
- Windows 目录中的 xfz1986 是 Windows 10/11 USB 副屏驱动，不适用于 macOS。
- 本目录包含运行所需的 Python 源码，安装完成后可以拔出 U 盘。
