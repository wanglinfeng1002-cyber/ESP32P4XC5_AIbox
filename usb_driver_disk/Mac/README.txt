Sila Codex Pet macOS 上位机

系统要求：
- macOS
- Python 3.10 或更新版本，并包含可创建窗口的 Tk 8.6 或更新版本
- 首次安装依赖时需要联网
- 已安装并登录 Codex Desktop

安装方法：
1. 双击 install.command。
2. 如果 macOS 阻止直接运行，请右键选择“打开”；也可以在终端执行：
   chmod +x install.command
   ./install.command
3. 脚本会把上位机复制到 ~/.codex_pet_host/macos，创建独立虚拟环境，
   安装 pyserial 与 PyObjC，然后打开一键部署窗口。
4. Homebrew Python 3.14 缺少 tkinter 时，先执行：
   brew install python-tk@3.14
   其他 Python 版本需安装对应的 python-tk@版本。
   也可以安装 python.org 提供的 macOS Python（包含 Tcl/Tk）。

安装排错：
- 脚本会跳过 Xcode 附带的旧 Python；现有环境不兼容时先保留备份再重建。
- 错误日志：~/.codex_pet_host/logs/install.log
- 仅安装并检查依赖，不打开窗口：bash install.command --check

首次使用需授权（屏幕上切换强度/倍速/听写依赖它）：
- 上位机通过 macOS 辅助功能(AX)操作 Codex Desktop 的选择器和听写按钮。
  系统按"解释器的真实路径"记账，venv/bin/python 只是符号链接，直接勾它无效。
- 一步定位：
  ~/.codex_pet_host/venv/bin/python ~/.codex_pet_host/macos/codex_desktop_mac.py grant
  会打开 系统设置 → 隐私与安全性 → 辅助功能，并在 Finder 里选中需要放行的
  python 可执行文件；把它拖进列表、勾选，然后执行 pm2 restart CodexPetHost。
- 查看授权状态：把上面的 grant 换成 trust。
- 升级 Homebrew Python 后路径会变，需要重新授权一次。
- 未授权或 Desktop 主窗口不在当前桌面空间时，屏幕上的切换会失败回退并
  播放错误音，后台日志 ~/.codex_pet_host/logs/host.log 会写明原因。
- 诊断：把 grant 换成 read（分步自检）、dump（导出控件树）、menu（导出选择器菜单）。

说明：
- Codex Pet 模式使用 macOS 自带的 USB CDC/MSC 驱动，无需安装 Windows INF。
- Windows 目录中的 xfz1986 是 Windows 10/11 USB 副屏驱动，不适用于 macOS。
- 本目录包含运行所需的 Python 源码，安装完成后可以拔出 U 盘。
