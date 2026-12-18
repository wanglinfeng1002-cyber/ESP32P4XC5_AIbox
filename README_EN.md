[简体中文](README.md) | **English**

# Sila P4+C5 Codex Pet USB Terminal (`codex-pet-usb`)

This branch ports the Codex Pet USB companion application to the **Sila P4+C5 AIbox** hardware (adapted cleanly for AIbox display, touch, AXP2101 PMU, and ES8389 audio pinouts).

## Key Features

- **6.2-inch AXS15260D MIPI-DSI Display**: `452×1280` physical, rendered in `1280×452` landscape via LVGL 9.5 with a 48×48 monochrome badge, 8 built-in fallback pet avatars, message feed, dual-window quota card (weekly + short window), subscription badge, and live session model / reasoning effort / output tok/s telemetry.
- **USB CDC + MSC Composite Device (`VID:PID=303A:4001`)**: Host companion pushes Codex events and dynamic pet packages over CDC while exposing an onboard 4 MiB `assets` FAT drive containing `Mac/` and `Windows/` tools.
- **Atomic A/B `pet_assets` Partition (`0xC10000`, ~1.94 MiB × 2 slots)**: Checks avatar ID & SHA-256 before uploading; validates header, payload CRC32, and SHA-256 before hot-swapping in LVGL (interrupted uploads fall back safely to the active slot).
- **Interrupt-Driven Touch & Audio**: AXS15260D touch on shared I2C1 (IO28/29) with `GPIO27` INT waking a dedicated `codex_touch` task; ES8389 codec plays mono-decoded Opus notification chimes duplicated to stereo channels.
- **Cross-Platform Host Tools (`tools/`)**: Windows & macOS GUI/CLI host apps, installers, Desktop UI automation (Windows UIA / macOS Accessibility), and unit/firmware-host regression tests.

## Hardware Adaptation (AIbox Pinout)

| Subsystem | AIbox Configuration |
| :--- | :--- |
| LCD Reset / Backlight | `GPIO26` / `GPIO30` |
| Touch Bus & Interrupt | I2C1 (`GPIO28` SDA / `GPIO29` SCL), `GPIO27` INT (RST shared with LCD, passed as NC) |
| Power Management | AXP2101 (`0x34` on I2C1, `AXP_IRQ=GPIO6`; ALDO2=1.8V, ALDO3=1.5V, ALDO4=3.3V; keeps P4X `DCDC3=0.9V`) |
| Audio Codec | ES8389 (no MCLK, `PA_CTRL=GPIO31`) |
| Orientation | Fixed landscape (`LV_DISPLAY_ROTATION_90`, RGB888 double-buffered in PSRAM) |

## Directory Overview

| Path | Role |
| :--- | :--- |
| `main/main.c` | AXP2101, LCD, LVGL, touch, and Codex Pet boot orchestration |
| `main/axs15260_lcd.c` | AIbox AXS15260D MIPI-DSI panel driver |
| `main/codex_link.c` | USB CDC JSON protocol (v5) & binary pet-asset receiver |
| `main/codex_sound.cpp` | ES8389 Opus chime decoder & stereo output |
| `components/codex_pet/` | Pet UI, A/B storage, message stream, bubbles, quota bar, fonts & built-in avatars |
| `components/esp_lcd_axs15260/` | AXS15260D LCD & touch driver with I2C recovery |
| `tools/` | Codex session tracker, GUI host, installers, and regression tests (`test_*.py`) |
| `usb_driver_disk/` | Source directory for onboard USB drive (`Mac/` host & `Windows/` utilities) |

## Interactive Controls & Telemetry (Protocol v5)

- **Quota & Plan Card**: Reads official `account/rateLimits/read` (`limitId=codex`, 10080-min weekly window in `secondary` + optional short window in `primary`), displays plan badges (`Plus` / `Pro`), and color-codes remaining quota (`>50%` blue, `20–50%` amber, `≤20%` red with edge-triggered low-quota chime).
- **Session Telemetry (`session_status`)**: Streams active model, 6-level reasoning effort (`low / medium / high / xhigh / max / ultra`), and EMA-smoothed output speed (`α=0.4`, ignoring guardian approval subagent sessions).
- **Bottom Controls & Voice Dictation**:
  - Bottom bar controls next-send reasoning effort and fast mode via context-verified `control_snapshot / control_action / control_result` tokens (Windows UIA supported; macOS reports not-ready for bottom picker without modifying global config).
  - Tapping the top-left logo toggles Desktop voice dictation (`set_dictation`, supported on Windows UIA and macOS Accessibility).
- **Codex Desktop 26.930 / CLI 0.160 Compatibility**: Supports migrated cloud pet IDs (`pet_<hex>` via `.codex-global-state.json`), 6-tier effort table, `UserMessage` item events, and SQLite `threads.updated_at` session ordering.

## Dynamic Pet Packages (CPET v2)

- 8 built-in avatars render directly from firmware flash; custom `.cpet` packages (`96×104` I8 indexed frames scaled 2× to `192×208` in LVGL, ~613 KiB) can be placed in `%USERPROFILE%\.codex\avatar_assets\<id>.cpet` (Windows) or `~/.codex/avatar_assets/<id>.cpet` (macOS).
- Build custom or community pet packages:

```bash
# Built-in source WebP to CPET package
python tools/build_pet_assets.py --format package --pets codex seedy

# Community pet pack installed via petscodex
npx petscodex install pikachu
python3 tools/build_pet_assets.py --user --pets pikachu
```

## Build, Host Apps & Regression Tests

- **Target Silicon**: ESP32-P4X (v3.x) with **ESP-IDF v5.5.5** (`CONFIG_ESP32P4_SELECTS_REV_LESS_V3=n`, `CONFIG_ESP32P4_REV_MIN_300=y`, 400 MHz CPU, `phy_clk_src=0`). First flash with the dynamic partition table requires a full `idf.py flash` to write `assets` (`0x810000`) and create `pet_assets` (`0xC10000`).
- **Host Launchers**:
  - Windows: `tools\run_host_windows.cmd` (or `tools\run_host_debug_windows.cmd`)
  - macOS: `./tools/run_host_mac.command` (requires Python 3.10+ with Tk 8.6+ and Accessibility permission for dictation)
  - CLI Tail: `python tools/codex_tail.py`
- **Regression Tests**:
  ```powershell
  .host_venv/Scripts/python.exe -m unittest discover -s tools -p 'test_*.py'
  .host_venv/Scripts/python.exe tools/firmware_host/run_tests.py
  ```

> For complete reliability fix changelogs, macOS notarization commands, and detailed hardware verification logs, please refer to the full [Chinese README](README.md) and [Firmware Host Test Guide](tools/firmware_host/README.md).
