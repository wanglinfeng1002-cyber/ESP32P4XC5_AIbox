Sila Windows USB 副屏驱动

驱动版本：xfz1986_usb_graphic 1.2.25.2
适用硬件 ID：USB\VID_303A&PID_2987、USB\VID_303A&PID_2986&MI_00

安装方法：
1. 先给开发板烧录并运行 usb-secondary-display 副屏固件。
2. 确认设备管理器中出现 VID_303A&PID_2987。
3. 双击 install_driver.cmd，允许管理员权限并等待 pnputil 安装完成。
4. 重新拔插 USB 线。

说明：
- 当前 Codex Pet 的 VID_303A&PID_4001 是 CDC + U 盘复合设备，使用 Windows
  内置驱动，不会绑定此副屏显示驱动。
- 本目录直接提供 xfz1986_usb_graphic.inf、签名目录文件 CAT 和 UMDF DLL，
  不再使用来源口径不清晰的外层 EXE 安装包。
- xfz1986_usb_graphic.cat 已通过 Windows 签名验证，签名者为
  Chengdu Qiqiao Software Co., Ltd。
