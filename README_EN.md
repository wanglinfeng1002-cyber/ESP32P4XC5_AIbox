[简体中文](README.md) | **English**

# ESP32-P4 Dual-Panel & Dual-Camera Direct Preview (`dual-panel-dual-camera`)

MIPI-DSI display + MIPI-CSI camera direct-preview firmware for the Sila P4+C5 AIbox. **All 4 combinations of 2 panels × 2 cameras are supported**: the display panel is chosen at build time via `menuconfig`, while the camera sensor is auto-detected at runtime via SCCB address—and its AXP2101 power rails are adjusted automatically.

The video hot path bypasses LVGL completely:

```text
Camera MIPI CSI -> esp_video (ISP) -> PPA Crop & Scale -> DSI Panel Framebuffer
```

This eliminates multi-stage copies (`camera -> LVGL image -> LVGL render -> DSI`), matching official ESP-IDF `camera/mipi_isp_dsi` and `ppa/ppa_dsi` performance.

## Supported Hardware Combinations

| Panel | Resolution | Selection |
| :--- | :--- | :--- |
| ST7703 4.0-inch square | 720×720 | `menuconfig`, Default (current P4X board with OV2710) |
| ST7701 2.76-inch round | 480×480 | `menuconfig` |

| Camera Sensor | SCCB Address | Sensor Mode | Selection |
| :--- | :--- | :--- | :--- |
| SC2336 | `0x30` | RAW10 1920×1080 30fps | Auto-detected |
| OV2710 | `0x36` | RAW10 1280×720 25fps | Auto-detected |

Both camera drivers are compiled in with non-conflicting SCCB addresses—**swap camera modules freely without reconfiguring or reflashing**.

## Switching Hardware

- **Display Panel (rebuild & flash)**: Run `idf.py menuconfig` → **Display Panel Selection** → **LCD panel model**, then `idf.py build flash` (no `fullclean` needed). Update `sdkconfig.defaults` to change defaults persistently.
- **Camera Module (plug and play)**: No configuration change required; boot logs print the probed sensor (`SCCB 认板结果`) and applied ALDO rails.

## Two-Stage Camera Power-Up

OV2710 and SC2336 require opposing ALDO3/ALDO4 voltages, so applying the wrong rail blindly risks over-voltage damage (e.g., 2.8 V into OV2710's 1.5 V DVDD):

| Power Rail | Board Net | OV2710 | SC2336 | Probe Stage (Safe Min) |
| :--- | :--- | :--- | :--- | :--- |
| ALDO2 | C1V8 | 1.8 V | 1.8 V | 1.8 V |
| ALDO3 | C1V5 | **1.5 V** | **2.8 V** | 1.5 V |
| ALDO4 | C3V3 | **3.3 V** | **2.8 V** | 2.8 V |

1. `axp2101_init()` brings up per-rail minimums (`ALDO2=1.8V`, `ALDO3=1.5V`, `ALDO4=2.8V`) so SCCB I/O responds safely without over-voltage.
2. `apply_camera_power_by_probe()` probes `0x36` and `0x30`, then steps the rails to the detected sensor's nominal voltages (if both respond, it halts switching and warns; if neither responds, it uses the `menuconfig` fallback model, default OV2710).

> Note: OV2710's `1.5V/3.3V` values were derived from historical net names (`C1V5`/`C3V3`); verify against your schematic when adapting custom boards.

## Aspect-Preserving Crop & PPA Scaling

ESP32-P4 PPA scaling factors are quantized to integer multiples of `1/16`. To maximize field of view without exceeding output bounds or adding letterboxing, the firmware searches upward on the `1/16` grid for the smallest factor that divides the panel dimensions cleanly, derives the centered even-aligned crop window (preserving Bayer phase), and scales directly into the DSI framebuffer:

| Panel | Camera | Scale Factor | Crop Window | Notes |
| :--- | :--- | :--- | :--- | :--- |
| 720×720 | 1920×1080 | 0.75 | 960×960 | Oversampled, lower noise |
| 720×720 | 1280×720 | 1.00 | 720×720 | 1:1 hardware copy |
| 480×480 | 1920×1080 | 0.50 | 960×960 | Oversampled |
| 480×480 | 1280×720 | 0.75 | 640×640 | Oversampled |

## Project Files & Pinout

| File | Role |
| :--- | :--- |
| `main/main.c` | Entry point: 2-stage PMU power-up, SCCB probe, panel init, PPA → DSI direct scanout |
| `main/lcd_panel.h` / `lcd_panel_select.c` | Panel descriptor table & menuconfig selector |
| `main/st7703_lcd.c/.h` | ST7703 720×720, 2-lane 480 Mbps, DPI 46 MHz |
| `main/st7701_lcd.c/.h` | ST7701 480×480, 2-lane 400 Mbps, DPI 20 MHz |
| `main/app_video.c/.h` | `esp_video` / V4L2 capture & FPS logging |
| `main/boards/sila-p4c5/pmu_axp2101.cpp/.h` | AXP2101 probe voltages & `axp2101_set_camera_rails()` |
| `main/lvgl_demo.c/.h` | Optional LVGL + GT911 hook (not on video hot path) |

| Signal | P4 GPIO |
| :--- | :--- |
| LCD_RST / LCD_BL (Active High) | IO26 / IO30 |
| Camera SCCB SDA / SCL | IO7 / IO8 |
| AXP2101 & GT911 I2C SDA / SCL | IO28 / IO29 |
| GT911 INT / RST | IO27 / NC |
| AXP2101 IRQ | IO6 (Active Low) |

MIPI-DSI and MIPI-CSI use dedicated PHY pins; DSI PHY power is supplied by internal LDO channel 3 (`2500 mV`).

## Key Configuration & Image Quality

- **ESP32-P4X (v3.x, ESP-IDF ≥ v5.5.3)**: `CONFIG_ESP32P4_SELECTS_REV_LESS_V3=n`, `CONFIG_ESP32P4_REV_MIN_300=y`, 400 MHz CPU, `phy_clk_src=0`, HEX 200 MHz PSRAM, 16 MB Flash.
- **`esp_video ^2.4.1`**: Fixes v3.x `ISP_AWB: subwindow exceeds window range` bug from 1.3.1 and brings automatic IPA AE/AWB/gamma/sharpen control.
- **SC2336 Image Quality**: Uses `RAW10_1920X1080_30FPS` (index 5) + `CONFIG_CAMERA_SC2336_ANA_GAIN_PRIORITY=y` for 10-bit dynamic range, lower low-light noise, and full sensor FOV (switch format index back to `0` for 720p30 if FPS drops below 30 fps).

## Build & Troubleshooting

Build with **ESP-IDF v5.5.5** (`idf.py build` → `idf.py -p <PORT> flash monitor`). Confirm `panel_fb=是` and `30.0 fps` in boot logs.

- **Backlight on, screen black**: Check selected panel model first; enable `PANEL_COLOR_TEST_ENABLE=1` in `main/main.c` to cycle R/G/B/W test frames and isolate panel vs. video path.
- **Camera detected, stream fails (`subwindow exceeds window range`)**: Ensure `esp_video` ≥ `2.2.0` in `main/idf_component.yml` and rebuild.
- **No SCCB response (`0x36/0x30`)**: Check FPC seating, measure actual ALDO2/3/4 voltages with a multimeter, or rely on the fallback model probe path.
