![ESP32-P4X AIBox Board and Windows USB Round Display Overview](docs/readme-banner.png)

[简体中文](README.md) | **English** · [Panel Config](main/panel_select.h) · [USB Secondary Display](main/usb_screen/README.md) · [Windows Verification Tool](tools/P4X_OneClick_Flasher/README.md)

# ESP32-P4X + ESP32-C5 AIBox

This `main` firmware targets two primary workflows. When powered standalone, it verifies Wi-Fi, SD card, audio, and onboard sensors over serial logs. When connected to Windows 10 or 11, it turns the onboard MIPI-DSI panel into a USB extended secondary display.

| Default Setup | Branch Parameters |
| --- | --- |
| Mainboard | ESP32-P4 v3.x (P4X), 16 MB Flash, ESP32-C5 Wi-Fi over SDIO |
| Display | 2.1-inch ST7701 round panel, 480 × 480, RGB565, non-touch |
| Build Environment | ESP-IDF 6.1, target `esp32p4`, keep repository [sdkconfig](sdkconfig) |
| USB Ports | **P4 Download Port** for flashing & serial logs; **USB-OTG Data Port** for Windows secondary display |

## First Build

Run inside an activated ESP-IDF 6.1 terminal. The first build requires internet access to fetch [component dependencies](main/idf_component.yml).

```sh
# GitHub
git clone -b main --single-branch https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox.git
cd ESP32P4XC5_AIbox
idf.py build

# Gitee Mirror
# git clone -b main --single-branch https://gitee.com/Ergou-/esp32-p4xc5-aibox.git
```

The default 2.1-inch panel builds out of the box. To use another panel, select it first per the table below and rebuild.

## Selecting a Display Panel

| Panel | Windows Resolution | Touch |
| --- | --- | --- |
| **2.1-inch ST7701** · 480 × 480 | 480 × 480 | None (HID touch disabled) |
| 2.8-inch ST7701 · 480 × 480 | 480 × 480 | CST826, HID touch report |
| 6.2-inch AXS15260D · 452 × 1280 | 1280 × 452 | AXS15260, HID touch report |

Run `idf.py menuconfig`, open **USB Extend Screen Configuration**, pick the **MIPI-DSI panel model**, and match the Windows width/height settings. Enable touch feedback for touch-capable panels. Save and run `idf.py build`.

Both round panels use RGB565 in native orientation. The 6.2-inch bar panel uses RGB888; ESP32-P4 rotates the Windows landscape frame 90° onto the panel and applies inverse touch coordinate mapping.

## Flashing and Boot

Once `Project build complete` appears, verify the board model and serial port, and back up any data you want to keep. Connect the **P4 Download Port** to your computer and replace `PORT` with the actual serial port name.

```sh
idf.py -p PORT flash monitor
```

The P4 application embeds four ESP32-C5 firmware images. On first boot or whenever the image fingerprint changes, P4 automatically flashes C5 over SDIO, verifies each partition, and saves the fingerprint in NVS. Keep power stable during this process. Normal updates only require flashing P4; for standalone C5 maintenance, refer to the [C5 Slave Flashing Guide](c5_hosted_slave/README_C5_SDIO_HOSTED_烧录说明.md).

After `C5 已响应 Req_WifiStart` appears on the serial console, you can observe periodic Wi-Fi scan results. Press `Ctrl+]` to exit the monitor.

## Using as a Windows Secondary Display

1. Connect the **USB-OTG Data Port** to a Windows 10 or 11 PC and open the virtual USB driver disk exposed by the board.
2. Run `usb_graphic_250224.exe` from the drive to install the display driver, then replug the USB cable.
3. In Windows **Settings → System → Display**, choose **Extend these displays** and set the resolution per the table above. For touch panels, map touch input to the secondary display via **Control Panel → Tablet PC Settings → Setup**.

Frames arrive over USB Vendor Bulk and are hardware-JPEG-decoded on ESP32-P4 before scanout. The driver disk is served from the onboard Flash `assets` partition and remains available even without an SD card. **macOS can mount the driver disk, but no macOS secondary display driver is currently available.** See [USB Secondary Display Notes](main/usb_screen/README.md) for protocol, touch mapping, and platform details.

## Power-On Hardware Checklist

| Subsystem | Action & Expected Behavior |
| --- | --- |
| C5 & Wi-Fi | Confirm `C5 已响应 Req_WifiStart` in serial logs. Scans run every 30 s by default, sorted by RSSI descending. |
| SD Card | Insert a FAT-formatted card before power-on; check for `SD卡扫描完成` and listed files. |
| Display & Touch | Drag a window onto the secondary display in Windows to verify orientation and edges; tap all four corners on touch panels to check coordinate mapping. |
| ES8389 Audio | Connect a speaker before power-on and verify the boot chime plays. |
| SC7A20 Accelerometer | Shake and hold still; observe 3-axis readings and `SC7_INT` GPIO interrupt logs. |
| AXP2101 PMU | Short-press the power button; check for GPIO interrupt, low level, and cleared high level in the same event. |

For Windows batch verification, use the [One-Click Flasher & Verification Tool](tools/P4X_OneClick_Flasher/README.md). By default it only captures logs and writes firmware only when the flash toggle is enabled.

## SDIO & SD Card Pinout

ESP32-C5 and the SD card share the P4 SDMMC host. On boot, P4 completes C5 first-time flashing, initializes ESP-Hosted on Slot 1, and then mounts the SD card on Slot 0.

| Interface | P4 Pins | Configuration |
| --- | --- | --- |
| C5 SDIO (Slot 1) | CLK IO18, CMD IO19, D0 IO14, D1 IO15 | 10 MHz during first flash, 40 MHz at runtime; 1-bit bus. D1 acts as the runtime interrupt line. |
| C5 Boot Control | IO53 → C5 GPIO28 (BOOT), IO54 → C5 EN | P4 drives C5 into download mode and resets it back to normal boot. |
| SD Card (Slot 0) | CLK IO43, CMD IO44, D0–D3 on IO39–IO42 | 4-bit bus, powered by internal LDO4. |

Existing P4X boards exhibited D2/D3 readback anomalies in 4-bit mode, so this repository keeps 1-bit SDIO enabled. When adapting custom boards and troubleshooting C5 enumeration failures or `failed to read registers`, verify bus width, BOOT/EN timing, and wiring first. [C5 First-Flash Implementation](main/c5_sdio_flasher.c) · [SD Card Scanner](main/sd_scanner.c) · [Boot Sequence](main/main.c)

## Other Applications & Branches

Each branch maintains its own board profile and SDK configuration. Check panel type, chip revision, and ESP-IDF version before switching.

| Project | Branch | Default Hardware & Purpose | Browse |
| --- | --- | --- | --- |
| Multi-Panel Display | `mipi_lcd` | 10.2-inch FL51277 bar display (33 selectable panels), SD card MJPEG & LVGL | [GitHub](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/tree/mipi_lcd) · [EN README](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/blob/mipi_lcd/README_EN.md) · [Gitee](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/mipi_lcd) |
| Direct Camera Preview | `dual-panel-dual-camera` | 4-inch ST7703, auto-detects OV2710 or SC2336, optional 2.76-inch round panel | [GitHub](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/tree/dual-panel-dual-camera) · [EN README](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/blob/dual-panel-dual-camera/README_EN.md) · [Gitee](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/dual-panel-dual-camera) |
| Touch USB Display | `codex/usb-screen-reliability` | 5.08-inch JD9365TX or 6.2-inch AXS15260D, focused on USB recovery & touch | [GitHub](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/tree/codex/usb-screen-reliability) · [EN README](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/blob/codex/usb-screen-reliability/README_EN.md) · [Gitee](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/codex%2Fusb-screen-reliability) |
| Xiaozhi Round Screen | `xiaozhi-p4c5` | 2.8-inch ST7701, voice dialogue & SD card animated expressions | [GitHub](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/tree/xiaozhi-p4c5) · [EN README](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/blob/xiaozhi-p4c5/README_EN.md) · [Gitee](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/xiaozhi-p4c5) |
| Desk Assistant | `6.2in-desk-setup` | 6.2-inch AXS15260D, voice AI, flip clock, alarms, countdown & mini-games | [GitHub](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/tree/6.2in-desk-setup) · [EN README](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/blob/6.2in-desk-setup/README_EN.md) · [Gitee](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/6.2in-desk-setup) |
| Codex Pet | `codex-pet-usb` | 6.2-inch AXS15260D, displays desktop session status, quota & pet avatar over USB | [GitHub](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/tree/codex-pet-usb) · [EN README](https://github.com/wanglinfeng1002-cyber/ESP32P4XC5_AIbox/blob/codex-pet-usb/README_EN.md) · [Gitee](https://gitee.com/Ergou-/esp32-p4xc5-aibox/tree/codex-pet-usb) |

## License

The public mainline of this repository is licensed under [GNU LGPL v3](LICENSE). Third-party components remain subject to their respective licenses, such as [AXS15260 Driver](components/esp_lcd_axs15260/idf_component.yml), [XPowersLib AXP2101 Driver](components/XPowersLib/src/XPowersAXP2101.tpp), and [protobuf-c](c5_hosted_slave/main/common/protobuf-c/LICENSE). Redistribution of the Windows display driver installer is subject to its rights holder's license.

## Contact

For board adaptation and usage questions, reach out to **SILA**:

- Email: [wanglinfeng1002@gmail.com](mailto:wanglinfeng1002@gmail.com)
- WeChat: Scan the QR code below

<img src="docs/sila-wechat.jpg" alt="SILA WeChat QR Code" width="240">
