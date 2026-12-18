[简体中文](README.md) | **English**

# ESP32-P4 USB Secondary Display (AXS15260D / JD9365TX)

This branch turns the Sila P4+C5 AIbox MIPI-DSI screen into a Windows USB extended display with HID touch feedback and an onboard MSC driver disk (exposing the built-in Windows display driver installer out of the box). USB secondary display mode runs by default; disabling it falls back to OV2710 MIPI-CSI direct camera preview.

Current `sdkconfig` selects the 5.08-inch JD9365TX (`720×720`); the 6.2-inch AXS15260D (`452×1280` physical, `1280×452` landscape in Windows) is also supported. The portrait parameters below describe AXS15260D—remember to sync Windows width/height when switching panels.

Reliability improvements include streaming frame reassembly, disconnect/timeout recovery, JPEG dimension/stride checks, reliable HID reporting, and MSC sector-write optimizations. Display uses triple framebuffers recycled safely on refresh boundaries, with a default pool of 4 input JPEG buffers feeding a parallel 2-stage hardware JPEG decode + PPA pipeline. See [Reliability Fix Notes](main/usb_screen/可靠性修复说明.md) and [Test Guide](tests/README.md).

AXS15260D has been flashed and verified for USB enumeration, Windows video, touch, and driver-disk readback; a user-reported edge flicker at power-on remains open and is not yet considered fixed. JD9365TX is currently build-verified only.

## OS Support

| OS | Status | Notes |
| :--- | :--- | :--- |
| Windows 10 / 11 | Supported | Install the Windows IDD driver from the onboard USB drive to use as a `1280×452` extended monitor with touch. |
| macOS | Display not supported | macOS mounts the MSC driver disk and may enumerate HID touch, but has no host display driver for the Vendor Bulk display interface. |

This USB display pipeline is a custom Windows IDD + Vendor Bulk protocol (not DisplayPort Alt Mode or UVC). Supporting macOS display output requires a separate macOS host driver and virtual display implementation.

## Default USB Display Pipeline

```text
Windows IDD Virtual Display 1280x452
    -> JPEG Compression
    -> USB HS Vendor Bulk (latest-frame-wins, drop on backlog)
    -> ESP32-P4 Hardware JPEG Decode to RGB888 (Pipeline Stage 1)
    -> PPA Hardware 90° Rotation directly into Triple DPI Framebuffers (Stage 2, refresh-synced)
    -> AXS15260D 452x1280 Panel Scanout

Touch: AXS15260 INT (GPIO27) -> Debounce -> Inverse Rotation Mapping -> USB HID Touchscreen -> Windows
```

See `main/usb_screen/README.md` for full pipeline and coordinate mapping details.

## Key Files

| Path | Role |
| :--- | :--- |
| `main/main.c` | Initializes AXP2101 & AXS15260D; starts USB display or OV2710 preview per config |
| `main/axs15260_lcd.c/.h` | AXS15260D MIPI-DSI, RGB888 framebuffer, and backlight initialization |
| `components/esp_lcd_axs15260` | AXS15260D panel init sequence, DPI wrapper, and touch driver |
| `main/usb_screen/` | TinyUSB Vendor + HID, framebuffers, JPEG decode, PPA rotation, and touch report |
| `main/app_video.c/.h` | OV2710 V4L2 capture path when USB screen mode is disabled |
| `main/boards/sila-p4c5/pmu_axp2101.cc/.h` | AXP2101 initialization and peripheral rails |
| `components/XPowersLib` | AXP2101 driver dependency |

## AXS15260D Panel Parameters

- Physical resolution: `452×1280` (Windows landscape: `1280×452`)
- MIPI-DSI: 2-lane, `1000 Mbps/lane`; DPI pixel clock: `48 MHz`; format: RGB888 (24 bpp)
- Framebuffers: 3 in USB display mode, 2 in camera mode
- Init commands & timing: `components/esp_lcd_axs15260/include/esp_lcd_axs15260.h`

## Pinout & Power

| Signal | P4 GPIO |
| :--- | :--- |
| LCD_RST | IO26 |
| LCD_BL (Active High) | IO30 |
| AXS15260D TP_INT | IO27 |
| AXS15260D TP_SDA / AXP2101 SDA | IO28 |
| AXS15260D TP_SCL / AXP2101 SCL | IO29 |
| OV2710 SCCB SDA / SCL | IO7 / IO8 |

MIPI-DSI and MIPI-CSI lanes use dedicated ESP32-P4 PHY pins. `TP_RST` shares `IO26` with `LCD_RST`, so the touch driver must pass `rst=NC`; touch shares I2C1 with AXP2101 and runs INT-driven without idle polling. On Windows first use, map touch to the secondary screen via **Control Panel → Tablet PC Settings → Setup**.

AXP2101 rails: `ALDO2 = 1.8V`, `ALDO3 = 1.5V`, `ALDO4 = 3.3V`.

## Key `sdkconfig.defaults` Settings

- `CONFIG_APP_USB_SCREEN_MODE=y`, `CONFIG_APP_USB_TOUCH_ENABLE=y` (composite PID `0x2986` retained even when touch is off)
- `CONFIG_USB_EXTEND_SCREEN_WIDTH=1280`, `HEIGHT=452`, `MAX_FPS=40`, `FRAME_LIMIT_B=2000000`, `BUFFER_COUNT=4` (tunable 3–6)
- `CONFIG_IDF_EXPERIMENTAL_FEATURES=y`: **Required** for 200 MHz HEX PSRAM + XIP; omitting it causes silent MSPI timing corruption in the DSI framebuffer
- L2 Cache: `256 KB`, Cache Line: `128 B`; fallback OV2710 path runs `1280×720 RAW10 25fps` (center-cropped to `1280×452` and PPA-rotated to `452×1280 RGB888`)

## ESP32-P4X (Silicon v3.x) Notes

Repository branches target **ESP32-P4X** (ESP32-P4 v3.x, tested on v3.2) with **ESP-IDF v5.5.5** (`v3.x` and `v1.x` firmware are incompatible):

- `CONFIG_ESP32P4_SELECTS_REV_LESS_V3=n`, `CONFIG_ESP32P4_REV_MIN_300=y`, `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400=y`
- `phy_clk_src` set to `0` for automatic clock source selection (`v1.x → PLL_F20M`, `v3.x → XTAL`)
- `CONFIG_ESP_HOSTED_SDIO_1_BIT_BUS=y` (D1=IO15 interrupt) for C5 Wi-Fi branches
- AXP2101 keeps default `DCDC3=0.9V` enabled; `esp_video` uses `^2.4.1` (≥ 2.2.0)

## Build

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
$env:IDF_TOOLS_PATH = 'C:\Espressif'
$env:IDF_PYTHON_ENV_PATH = 'C:\Espressif\python_env\idf5.5_py3.11_env'
cmd /c '"C:\Espressif\frameworks\esp-idf-v5.5.4\export.bat" && idf.py build'
```

Verify `Project build complete.` and confirm panel init, orientation, colors, and active area on hardware after flashing.
