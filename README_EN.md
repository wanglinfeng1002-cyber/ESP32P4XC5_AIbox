[简体中文](README.md) | **English**

# ESP32-P4 MIPI-DSI Displays + LVGL (`mipi_lcd`)

The `mipi_lcd` branch provides multi-panel MIPI-DSI support for the ESP32-P4X AIbox, including LVGL, capacitive touch, and SD card MJPEG video playback. One display is selected at compile time; the current default is the **10.2-inch FL51277 bar panel** (`440×1920`, RGB888, Sitronix TDDI touch). Target silicon is **ESP32-P4 v3.x**.

**33 selectable panel profiles** cover 19 active resolutions (20 with touch, 13 non-touch). Match by full module part number and touch IC—panels of the same diagonal size may require different initialization tables.

[Full Panel Matrix & Verification Log](docs/branches/mipi_lcd.md) · [Panel Selection Header](main/lcd_panel_select.h) · [Changelog](CHANGELOG.md)

## Recent Additions & Updates

Nine new panel profiles were added over baseline `56d4b6a0` while keeping all 24 existing entries:

| Size & Module | Active Resolution | Touch IC | `LCD_PANEL_ACTIVE` Value |
| --- | --- | --- | --- |
| 2.8-inch HL028BWV8541DCT4 | 480×480 | CST836U | `lcd_panel_st7701s_2_8in` |
| 3.4-inch HL034BHD8893ANT | 800×800 | None | `lcd_panel_hl034bhd8893ant` |
| 3.49-inch HL035BVG8899ANT | 640×480 | None | `lcd_panel_jd9365da_3_49in` |
| 4.0-inch HL040BHD8904ACT | 720×720 | FT6336U | `lcd_panel_hl040bhd8904act` |
| 4.5-inch HL045SG001-M | 1024×768 | None | `lcd_panel_gh7002_4_5in` |
| 6.9-inch HD69005C30-V1 | 280×1424 | GT9110 | `lcd_panel_hd69005_6_9in` |
| 7.0-inch GX070R-40MT-A1 | 1080×1080 | GT9271 | `lcd_panel_fl5893_7in` |
| 7.6-inch GX076-30MB-A1 (Touch) | 800×800 | GT911 | `lcd_panel_ili9881c_7_6in_gt911` |
| 11.6-inch JD9365TX · GXTI116-I4024E30A-01 | 408×1920 | In-Cell | `lcd_panel_jd9365tx_11_6in` |

The 6.2-inch AXS15260D keeps `lcd_panel_axs15260_6_2in`, updated to 61 MHz with CST826-first touch probing (compiled; hardware display/touch verification pending along with 7.6-inch GX076 touch).

## Selecting a Panel

Uncomment exactly one `#define LCD_PANEL_ACTIVE` line in [main/lcd_panel_select.h](main/lcd_panel_select.h):

```c
#define LCD_PANEL_ACTIVE   lcd_panel_fl51277_10_2in
```

After building and flashing, check the module name in boot logs. Standard panels prioritize SD card MJPEG playback; remove the SD card or matching video file to enter LVGL widgets for touch testing. Press **BOOT (GPIO35)** to toggle portrait/landscape rotation.

### Panel-Specific Notes

- **12-inch GX610 Touch (`lcd_panel_gx610_12in`)**: Boots directly into a `1920×140` landscape Dock demo with touch highlights and sliders (sun slider controls GPIO30 LEDC PWM backlight from 20% to 100%). Non-touch GX610 follows the standard SD video + LVGL flow.
- **7.6-inch GX076-30MB-A1**: `lcd_panel_ili9881c_7_6in` (non-touch) and `lcd_panel_ili9881c_7_6in_gt911` (GT911) share 800×800 timing with 180° default rotation. The `1200×1200` GX076F uses a separate HX8279 driver; see [GX076 Notes](docs/ili9881c_7_6in.md).
- **6.2-inch AXS15260D**: Native `452×1280` (LVGL rotated 90° to `1280×452`), RGB888 2-lane `1000 Mbps/lane`, APLL `61 MHz` (~59.76 Hz), GPIO30 10 kHz 10-bit PWM backlight (85% → 740/1024 Gamma 2.0). Probes CST826 (`0x15`, 400 kHz) before built-in touch (`0x3B`, 100 kHz). See [AXS15260 README](components/esp_lcd_axs15260/README.md).
- **3.4-inch HL034BHD8893ANT (Non-touch)**: Separate from BOE QV034LDQ-N80 (`lcd_panel_jd9365da_3_4in`). Verify IOVCC (`1.65–1.95 V`, max `2.5 V`—do not apply `3.3 V`) and backlight (`24 V / 40 mA`). 2-lane `750 Mbps/lane`, APLL `45 MHz` (~60.88 Hz, verified flicker-free).
- **4.0-inch HL040BHD8904ACT**: 2-lane `750 Mbps/lane`, DPI `40 MHz` (~59.81 Hz, verified flicker-free), FT6336U touch probed at `0x48` then `0x38` (shared GPIO26 reset).
- **2.8-inch HL028BWV8541DCT4**: `lcd_panel_st7701s_2_8in` (RGB888, 2-lane `400 Mbps/lane`, `20 MHz` ~61.56 Hz, CST836U polled at `0x15` without re-pulsing GPIO26). Verified on hardware (`dd880986`).
- **6.9-inch HD69005C30-V1**: ID `38 21 1F`, FL7707N-family `0xB9 = F1 12 87`, 2-lane `750 Mbps/lane`, DPI `60 MHz` (~56.4 Hz), GT9110 touch (`0x5D` / `0x14`). Verify 30-pin FPC rails (VCI `2.8 V`, IOVCC `1.8 V`, BL `12 V / 40 mA`).
- **7.0-inch FL5893 Round**: `1080×1080` RGB888, 2-lane `720 Mbps/lane`, DPI `60 MHz` (~39.3 Hz, page 8 `0x20=0x33` for 2-lane + EoTp), GT9271 touch (`0x5D`, X/Y mirrored).
- **10.2-inch FL51277 Bar (Default)**: `440×1920`, `0xA4` switches 4-lane to 2-lane (`1000 Mbps/lane`), APLL `71.57 MHz` (`540×2209` ~60 Hz), Sitronix TDDI touch (`0x55`); see [fl51277_10_2in_lcd.c](main/display/panels/fl51277_10_2in_lcd.c).
- **11.6-inch JD9365TX**: Native `408×1920` (LVGL rotated 90° to `1920×408`), 2-lane `720 Mbps/lane`, DPI `60 MHz` (~59.6 Hz), In-Cell touch (`0x68`). **Do not mix P4X (`RST=IO26, BL=IO30`) and POE `maxbright_r1` (`RST=IO23, BL=IO26`) binaries.** Verified on ESP32-P4 v3.2 (`e3ef6d4b`).

## Directory Structure

```text
main/
├── main.c                    # Boot sequence & board GPIO definitions
├── lcd_panel_select.h        # Single panel selection entry point
├── display/
│   ├── lcd_panel.h           # Unified panel interface & descriptor
│   ├── lcd_display.c/.h      # Shared refresh, PPA rotation & anti-tearing
│   ├── lcd_touch_gt911.c/.h  # Shared GT911 attach & failure cleanup
│   ├── touch_recovery.h      # Stuck-touch release fallback for event-driven touch
│   └── panels/               # Per-module init tables, timing & driver families
├── lvgl_demo.c/.h            # LVGL widgets launcher & touch binding
├── rotate_key.c/.h           # BOOT key (GPIO35) orientation toggle
└── sd_video_player.c/.h      # SD card MJPEG video player
components/                   # Reusable LCD & touch drivers
tools/                        # Video asset & USB deployment scripts
```

## Build & Flash

Requires **ESP-IDF 6.1**. Activate ESP-IDF 6.1 and run `idf.py build` (on Windows PowerShell, `export.bat && idf.py build`). Ensure `CONFIG_LV_FONT_MONTSERRAT_26=y` stays enabled because the GX610 Dock compiles alongside the project.

### Silicon Revision

| Config Option | ESP32-P4 v3.x (Default) | ESP32-P4 v1.x |
| --- | --- | --- |
| `CONFIG_ESP32P4_SELECTS_REV_LESS_V3` | `n` | `y` |
| Minimum Revision | `CONFIG_ESP32P4_REV_MIN_300=y` | `CONFIG_ESP32P4_REV_MIN_100=y` |
| CPU Frequency | `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400=y` | `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_360=y` |

Flash full images using `build/flash_args` (avoid `--diff-with` incremental flashing), and monitor logs over USB Serial/JTAG (`Ctrl+]` to exit).

## AIbox Pinout

| Signal | GPIO |
| --- | --- |
| LCD_RST / TP_RST (Shared) | 26 |
| LCD_BL (Active High) | 30 |
| TP_SDA / TP_SCL / TP_INT | 28 / 29 / 27 |
| BOOT Rotation Key | 35 |
| SDMMC CLK / CMD | 43 / 44 |
| SDMMC D0 / D1 / D2 / D3 | 39 / 40 / 41 / 42 |

MIPI-DSI uses dedicated PHY pins (powered by internal LDO3; SD card uses LDO4).

## SD Card Video Playback

- Place videos in `/videos/` on the SD card matching the panel's **physical** resolution (priority: `ysjf_<W>x<H>_30fps.avi`, then `anime_`, `testsrc2_`, or any matching AVI; default panel checks `videos/ysjf_440x1920_30fps.avi`).
- Format: Standard RIFF AVI (no OpenDML), single-stream MJPEG (`YUVJ420P`), no audio; max 512 MiB, 120,000 frames, 2 MiB per frame.
- Loops automatically when matched without starting LVGL/touch; falls back cleanly to LVGL when absent or unreadable.
- Asset scripts live under `tools/` (`panel-videos.psd1`, `generate-panel-test-videos.ps1`, `prepare-ysjf-videos.ps1`, `copy-ysjf-to-sd.ps1`). For USB SD card upload, see [USB SD Bridge](tools/usb_sd_bridge/README.md).

## Adding a New Panel & Offline Tests

1. Add `main/display/panels/xxx_lcd.c/.h` exporting `lcd_panel_desc_t`.
2. Declare it in `main/display/lcd_panel.h`, register in `main/CMakeLists.txt`, and add an entry in `main/lcd_panel_select.h`.
3. Offline regression suites (no hardware required):
   - `python tools/test-deploy-video.py -v`
   - `python tools/test-lcd-recovery.py --cc <host-gcc-path>`
