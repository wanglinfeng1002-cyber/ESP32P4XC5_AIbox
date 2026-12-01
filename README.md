# ESP32-P4X + ESP32-C5 AIBox 主板固件

`main` 是 AIBox 主板的板级测试与 Windows USB 副屏固件。ESP32-P4X 驱动 MIPI-DSI 屏、SD 卡和音频，ESP32-C5 通过 SDIO 提供 Wi-Fi。接到 Windows 后，板子可以作为扩展显示器使用。独立上电时，可以通过串口查看周边热点、SD 卡和板载外设的运行情况。

**默认硬件组合为 ESP32-P4 v3.x（P4X）、16 MB Flash 和 ST7701 2.1 寸无触摸圆屏。** 仓库配置使用 ESP-IDF 6.1，编译目标名为 `esp32p4`。

## 分支导览

首次调试主板可以从 `main` 开始。需要适配其他屏幕或运行特定应用时，可按下表选择 Gitee 分支。

| 分支 | 适配硬件 | 主要用途 |
| --- | --- | --- |
| [main](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/main) | 默认 2.1 寸 ST7701 圆屏 | 检查 Wi-Fi、SD 卡、音频和板载传感器，也可用作 Windows USB 副屏。 |
| [mipi_lcd](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/mipi_lcd) | 多款 MIPI-DSI 屏，默认 7.6 寸 ILI9881C | 适配面板驱动，通过 LVGL 界面检查显示效果，或从 SD 卡播放 MJPEG 视频。 |
| [dual-panel-dual-camera](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/dual-panel-dual-camera) | 默认 4 寸 ST7703 方屏和 OV2710 摄像头，也支持 2.76 寸圆屏 | 将 MIPI-CSI 摄像头的实时画面直接显示在板载屏幕上。 |
| [codex/usb-screen-reliability](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/codex%2Fusb-screen-reliability) | 默认 5.08 寸 JD9365TX 方屏，可选 6.2 寸 AXS15260D | 将板载屏幕用作 Windows 触摸副屏，重点改进 USB 传输、断线恢复和触摸回传。 |
| [xiaozhi-p4c5](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/xiaozhi-p4c5) | 2.8 寸 ST7701 圆屏 | 运行小智语音助手，通过 BOOT 键切换对话状态，从 SD 卡加载表情动画。 |
| [6.2in-desk-setup](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/6.2in-desk-setup) | 6.2 寸 AXS15260D 条形屏 | 运行小智桌面助手，提供语音对话、翻页时钟、闹钟、倒计时和小游戏。 |
| [codex-pet-usb](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/codex-pet-usb) | 6.2 寸 AXS15260D 条形屏 | 通过 USB 接收电脑端的 Codex 会话消息、剩余额度及桌宠形象，并在屏幕上显示。 |

下文的选屏、构建和验收步骤适用于 `main`。其他分支请使用各自的板型和配置。

## 选择屏幕

| 面板 | 面板分辨率 | Windows 扩展屏 | 触摸 |
| --- | --- | --- | --- |
| **ST7701 2.1 寸圆屏（默认）** | 480 × 480，RGB565 | 480 × 480 | 无触摸，固件关闭 USB HID 触摸接口 |
| ST7701 2.8 寸圆屏 | 480 × 480，RGB565 | 480 × 480 | CST826，可通过 HID 回传 |
| AXS15260D 6.2 寸条形屏 | 452 × 1280，RGB888 | 1280 × 452，固件旋转 90° 输出 | AXS15260，可通过 HID 回传 |

更换屏幕时，在工程根目录运行 `idf.py menuconfig`，进入「USB 扩展副屏配置 → MIPI-DSI 面板型号」。按上表核对「Windows 侧宽度」和「Windows 侧高度」，需要触摸的面板同时启用「启用触摸回传」，保存后重新构建。

## 构建与烧录

在已激活的 **ESP-IDF 6.1** 终端中进入仓库根目录。保留仓库提供的 `sdkconfig`，其中已选择 P4 v3.x、400 MHz 和默认屏幕。首次构建需要下载[组件清单](main/idf_component.yml)中的依赖。

```sh
idf.py build
```

看到 `Project build complete` 后，将开发板的 **P4 下载口**接到电脑。把下面的 `PORT` 换成实际串口名，在同一目录烧录并查看启动日志。按 `Ctrl+]` 退出串口监视器。

```sh
idf.py -p PORT flash monitor
```

P4 应用已内嵌四段 C5 镜像。首次上电或镜像指纹变化时，P4 会通过 SDIO 为 C5 烧录并逐段校验，成功后把指纹写入 NVS。常规构建和烧录只需操作 P4。单独维护 C5 时可查阅 [C5 从机烧录说明](c5_hosted_slave/README_C5_SDIO_HOSTED_烧录说明.md)。

## 用作 Windows 副屏

1. 将板上的 **USB-OTG 数据口**连接到 Windows 10 或 11 电脑，打开设备提供的 USB 驱动盘。
2. 运行盘内的 `usb_graphic_250224.exe` 安装显示驱动，完成后重新插拔 USB。
3. 在 Windows「设置 → 系统 → 显示」中选择「扩展这些显示器」，按上表设置分辨率。使用触摸面板时，可在「控制面板 → 平板电脑设置 → 设置」中把触摸映射到副屏。

设备通过 USB Vendor Bulk 接收画面，P4 硬件解码 JPEG 后送屏。驱动盘来自板载 Flash 的 `assets` 分区，拔出 SD 卡仍可使用。macOS 可以挂载驱动盘，当前仓库仅提供 Windows 显示驱动。协议、触摸映射和平台支持详见 [USB 副屏说明](main/usb_screen/README.md)。

## 上电后怎么验收

| 项目 | 操作与观察点 |
| --- | --- |
| C5 与 Wi-Fi | 查看串口中的 `C5 已响应 Req_WifiStart`。默认每 30 秒扫描一次，结果按 RSSI 从强到弱排列。 |
| SD 卡 | 上电前插入 FAT 格式的卡，观察 `SD卡 Slot 0 已挂载` 和后续文件扫描结果。 |
| 屏幕与触摸 | 在 Windows 中把窗口拖到副屏，检查画面方向和四边。带触摸的面板再点击四角，检查坐标映射。 |
| ES8389 音频 | 接好扬声器后上电，确认能听到开机提示音。 |
| SC7A20 加速度计 | 晃动后停稳，观察三轴读数变化以及 SC7_INT 的 GPIO 中断记录。 |
| AXP2101 电源管理 | 短按电源键，检查同次事件中出现 GPIO 中断、低电平以及清除后的高电平。 |

Windows 批量检测可使用[一键烧录与验收工具](tools/P4X_OneClick_Flasher/README.md)。工具默认只采集日志，开启烧录开关后才写入固件。

## SDIO 与 SD 卡接线

P4 的两个设备共用一个 SDMMC Host。启动时先完成 C5 首刷，再由 ESP-Hosted 初始化 Slot 1，随后挂载 Slot 0 的 SD 卡。

| 连接 | P4 引脚 | 配置 |
| --- | --- | --- |
| C5 SDIO（Slot 1） | CLK IO18、CMD IO19、D0 IO14、D1 IO15 | 首刷 10 MHz，运行 40 MHz，均使用 1-bit。运行时 D1 用作中断线。 |
| C5 启动控制 | IO53 → C5 GPIO28（BOOT），IO54 → C5 EN | P4 控制 C5 进入下载模式并恢复正常启动。 |
| SD 卡（Slot 0） | CLK IO43、CMD IO44、D0–D3 依次为 IO39–IO42 | 4-bit，片内 LDO4 供电。 |

已有 P4X 板在 4-bit 模式下出现过 D2/D3 读回异常，因此仓库保留 1-bit 配置。自行适配板卡时，若遇到 C5 枚举失败或 `failed to read registers`，先核对总线位宽、BOOT/EN 时序与接线。[C5 首刷实现](main/c5_sdio_flasher.c) · [SD 卡挂载实现](main/sd_scanner.c) · [启动流程](main/main.c)

## 许可

Gitee 公开主线的许可证为 [GNU LGPL v3](https://gitee.com/Ergou-/esp32-p4xc5-aibox/blob/main/LICENSE)。第三方组件以各自文件中的许可声明为准，例如 [AXS15260 驱动](components/esp_lcd_axs15260/idf_component.yml)、[XPowersLib 的 AXP2101 驱动](components/XPowersLib/src/XPowersAXP2101.tpp)和 [protobuf-c](c5_hosted_slave/main/common/protobuf-c/LICENSE)。Windows 驱动安装包的再分发须遵循其权利方授权。

## 联系作者

微信扫码添加 **SILA**，交流主板适配和使用问题。

<img src="docs/sila-wechat.jpg" alt="SILA 的微信联系二维码" width="240">
