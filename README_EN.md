[简体中文](README.md) | **English**

# ESP32-P4X + ESP32-C5 AIbox · Xiaozhi Round Screen (`xiaozhi-p4c5`)

This branch ports `xiaozhi-esp32` (`2.2.6`) to the **ESP32-P4X (v3.x) + ESP32-C5** AIbox mainboard with ESP-Hosted 1-bit SDIO Wi-Fi, voice dialogue, on-device AEC, AXP2101 power management, and SD card MJPEG expression animations.

## Supported Board Profiles

| Board Profile | Display & Touch | Highlights | Details |
| --- | --- | --- | --- |
| **`sila-p4c5-2.8in`** (Default) | 2.8-inch ST7701 round (`480×480`, RGB565) + CST826 touch | Voice dialogue, BOOT key provisioning/toggle, 5-category SD card MJPEG expression videos | [2.8-inch Board Guide](main/boards/sila-p4c5-2.8in/README.md) |
| **`sila-p4c5`** | 4-inch ST7703 square (`720×720`) + GT911 touch | ES8389 audio (16 kHz MCLK-less full-duplex + AEC), AXP2101, SD card | [4-inch Board Guide](main/boards/sila-p4c5/README.md) |

## Hardware & Environment Notes

- **Target Silicon & SDK**: ESP32-P4 v3.x (P4X) using **ESP-IDF v5.5.5** (v3.x and v1.x firmware are mutually incompatible).
- **Networking**: ESP32-C5 connected via 1-bit SDIO ESP-Hosted (see the `main` branch for flashing a blank C5 over SDIO from P4).
- **Audio & Power**: ES8389 codec (I2C0 + I2S, 16 kHz, PA enable on GPIO31) and AXP2101 PMU (I2C1 address `0x34`, `AXP_IRQ=GPIO6`).
- **SD Card Expression Videos (2.8-inch round)**: Place `480×480` `24fps` files (`standby.mjpeg`, `dialogue.mjpeg`, `happy.mjpeg`, `angry.mjpeg`, `surprised.mjpeg`) under `/sdcard/mjpeg/`; they are preloaded into PSRAM at startup.

## Build

Run in an activated ESP-IDF v5.5.5 environment:

```sh
# Default 2.8-inch round board
python scripts/release.py sila-p4c5-2.8in

# 4-inch square board
python scripts/release.py sila-p4c5
```

> Refer to the [2.8-inch Board Guide](main/boards/sila-p4c5-2.8in/README.md) and [4-inch Board Guide](main/boards/sila-p4c5/README.md) for full pinouts, DSI timing, AXP2101 power rails, and hardware verification notes.
