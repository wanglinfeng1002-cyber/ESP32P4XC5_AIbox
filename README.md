![ESP32-P4X AIBox 主板与 Windows USB 圆屏示意](docs/readme-banner.png)

**简体中文** | [English](README_EN.md) · [屏幕配置](main/panel_select.h) · [USB 副屏](main/usb_screen/README.md) · [Windows 验收工具](tools/P4X_OneClick_Flasher/README.md)

# ESP32-P4X + ESP32-C5 AIBox

这份 `main` 固件有两种常用场景。独立上电时，通过串口检查 Wi-Fi、SD 卡、音频和传感器。连接 Windows 10 或 11 后，可以把板载屏幕用作扩展显示器。

| 默认配置 | 本分支使用的参数 |
| --- | --- |
| 主板 | ESP32-P4 v3.x（P4X），16 MB Flash，ESP32-C5 通过 SDIO 提供 Wi-Fi |
| 屏幕 | 2.1 英寸 ST7701 圆屏，480 × 480，RGB565，无触摸 |
| 构建环境 | ESP-IDF 6.1，目标 `esp32p4`，保留仓库的 [sdkconfig](sdkconfig) |
| USB 接口 | **P4 下载口**用于烧录与日志，**USB-OTG 数据口**用于 Windows 副屏 |

## 第一次构建

在已激活 ESP-IDF 6.1 的终端中运行。首次构建需要联网获取 [组件依赖](main/idf_component.yml)。

```sh
# GitHub
git clone -b main --single-branch https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox.git
cd ESP32P4XC5_AIbox
idf.py build

# Gitee 镜像
# git clone -b main --single-branch https://gitee.com/Ergou-/esp32-p4xc5-aibox.git
```

使用默认 2.1 英寸屏时可以直接构建。换用其他面板，请先按下表选屏，再重新构建。

## 选择屏幕

| 面板 | Windows 分辨率 | 触摸 |
| --- | --- | --- |
| **2.1 英寸 ST7701** · 480 × 480 | 480 × 480 | 无，关闭 HID 触摸 |
| 2.8 英寸 ST7701 · 480 × 480 | 480 × 480 | CST826，HID 回传 |
| 6.2 英寸 AXS15260D · 452 × 1280 | 1280 × 452 | AXS15260，HID 回传 |

运行 `idf.py menuconfig`，进入「USB 扩展副屏配置」，选择「MIPI-DSI 面板型号」并核对 Windows 侧宽高。带触摸的面板同时启用触摸回传。保存后执行 `idf.py build`。

两款圆屏使用 RGB565 并保持原方向。6.2 英寸条形屏使用 RGB888，P4 将 Windows 横屏画面旋转 90° 送屏，触摸坐标做反向映射。

## 烧录与启动

看到 `Project build complete` 后，确认设备型号和串口，备份需要保留的数据。将 **P4 下载口**接到电脑，把 `PORT` 换成实际串口名。

```sh
idf.py -p PORT flash monitor
```

P4 应用内嵌四段 C5 镜像。首次启动或镜像指纹变化时，P4 会通过 SDIO 写入 C5 并逐段校验，成功后将指纹保存到 NVS。此时请保持供电。常规操作只需要烧录 P4，单独维护 C5 时参阅 [C5 从机说明](c5_hosted_slave/README_C5_SDIO_HOSTED_烧录说明.md)。

串口出现 `C5 已响应 Req_WifiStart` 后，可继续观察热点扫描结果。按 `Ctrl+]` 退出监视器。

## 用作 Windows 副屏

1. 将板上的 **USB-OTG 数据口**连接到 Windows 10 或 11 电脑，打开设备提供的 USB 驱动盘。
2. 运行盘内的 `usb_graphic_250224.exe` 安装显示驱动，完成后重新插拔 USB。
3. 在 Windows「设置 → 系统 → 显示」中选择「扩展这些显示器」，按上表设置分辨率。使用触摸面板时，可在「控制面板 → 平板电脑设置 → 设置」中把触摸映射到副屏。

设备通过 USB Vendor Bulk 接收画面，P4 硬件解码 JPEG 后送屏。驱动盘来自板载 Flash 的 `assets` 分区，拔出 SD 卡仍可使用。**macOS 可挂载驱动盘，当前没有可用的 macOS 副屏驱动。**协议、触摸映射和平台支持详见 [USB 副屏说明](main/usb_screen/README.md)。

## 上电后怎么验收

| 项目 | 操作与观察点 |
| --- | --- |
| C5 与 Wi-Fi | 查看串口中的 `C5 已响应 Req_WifiStart`。默认每 30 秒扫描一次，结果按 RSSI 从强到弱排列。 |
| SD 卡 | 上电前插入 FAT 格式的卡，观察 `SD卡扫描完成` 和后续文件扫描结果。 |
| 屏幕与触摸 | 在 Windows 中把窗口拖到副屏，检查画面方向和四边。带触摸的面板再点击四角，检查坐标映射。 |
| ES8389 音频 | 接好扬声器后上电，确认能听到开机提示音。 |
| SC7A20 加速度计 | 晃动后停稳，观察三轴读数变化以及 SC7_INT 的 GPIO 中断记录。 |
| AXP2101 电源管理 | 短按电源键，检查同次事件中出现 GPIO 中断、低电平以及清除后的高电平。 |

Windows 批量检测可使用[一键烧录与验收工具](tools/P4X_OneClick_Flasher/README.md)。工具默认只采集日志，开启烧录开关后才写入固件。

## SDIO 与 SD 卡接线

C5 和 SD 卡共用 P4 的一个 SDMMC Host。启动时先完成 C5 首刷，再由 ESP-Hosted 初始化 Slot 1，随后挂载 Slot 0 的 SD 卡。

| 连接 | P4 引脚 | 配置 |
| --- | --- | --- |
| C5 SDIO（Slot 1） | CLK IO18、CMD IO19、D0 IO14、D1 IO15 | 首刷 10 MHz，运行 40 MHz，均使用 1-bit。运行时 D1 用作中断线。 |
| C5 启动控制 | IO53 → C5 GPIO28（BOOT），IO54 → C5 EN | P4 控制 C5 进入下载模式并恢复正常启动。 |
| SD 卡（Slot 0） | CLK IO43、CMD IO44、D0–D3 依次为 IO39–IO42 | 4-bit，片内 LDO4 供电。 |

已有 P4X 板在 4-bit 模式下出现过 D2/D3 读回异常，因此仓库保留 1-bit 配置。自行适配板卡时，若遇到 C5 枚举失败或 `failed to read registers`，先核对总线位宽、BOOT/EN 时序与接线。[C5 首刷实现](main/c5_sdio_flasher.c) · [SD 卡挂载实现](main/sd_scanner.c) · [启动流程](main/main.c)

## 其他应用与分支

这些分支各自维护板型和配置。切换前请核对屏幕、芯片版本和所用的 ESP-IDF。

| 项目 | 分支 | 默认硬件与用途 | 浏览 |
| --- | --- | --- | --- |
| 多屏适配 | `mipi_lcd` | 10.2 英寸 FL51277 长条屏（33 款可选面板），支持 SD 卡 MJPEG 和 LVGL | [GitHub](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/tree/mipi_lcd) · [Gitee](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/mipi_lcd) |
| 摄像头直显 | `dual-panel-dual-camera` | 4 英寸 ST7703，自动探测 OV2710 或 SC2336，也可选 2.76 英寸圆屏 | [GitHub](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/tree/dual-panel-dual-camera) · [Gitee](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/dual-panel-dual-camera) |
| 触摸副屏 | `codex/usb-screen-reliability` | 5.08 英寸 JD9365TX 或 6.2 英寸 AXS15260D，侧重 USB 恢复与触摸 | [GitHub](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/tree/codex/usb-screen-reliability) · [Gitee](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/codex%2Fusb-screen-reliability) |
| 小智圆屏 | `xiaozhi-p4c5` | 2.8 英寸 ST7701，语音对话和 SD 卡表情动画 | [GitHub](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/tree/xiaozhi-p4c5) · [Gitee](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/xiaozhi-p4c5) |
| 桌面助手 | `6.2in-desk-setup` | 6.2 英寸 AXS15260D，语音、翻页时钟、闹钟、倒计时与小游戏 | [GitHub](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/tree/6.2in-desk-setup) · [Gitee](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/6.2in-desk-setup) |
| Codex Pet | `codex-pet-usb` | 6.2 英寸 AXS15260D，经 USB 显示电脑端会话消息、额度及桌宠形象 | [GitHub](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/tree/codex-pet-usb) · [Gitee](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/codex-pet-usb) |

## 许可

本仓库公开主线的许可证为 [GNU LGPL v3](LICENSE)。第三方组件以各自文件中的许可声明为准，例如 [AXS15260 驱动](components/esp_lcd_axs15260/idf_component.yml)、[XPowersLib 的 AXP2101 驱动](components/XPowersLib/src/XPowersAXP2101.tpp)和 [protobuf-c](c5_hosted_slave/main/common/protobuf-c/LICENSE)。Windows 驱动安装包的再分发须遵循其权利方授权。

## 联系作者

交流主板适配和使用问题，可通过以下方式联系 **SILA**：

- 邮箱：[wanglinfeng1002@gmail.com](mailto:wanglinfeng1002@gmail.com)
- 微信：扫码添加下方二维码

<img src="docs/sila-wechat.jpg" alt="SILA 的微信联系二维码" width="240">
