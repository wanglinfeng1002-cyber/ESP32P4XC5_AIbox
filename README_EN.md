[简体中文](README.md) | **English**

# ESP32-P4/C5 AIbox (`6.2in-desk-setup`)

The `6.2in-desk-setup` branch is upgraded to **Xiaozhi 2.6.0** and migrated to **ESP-IDF v6.1** for board target `sila-p4c5-6.2in`: ESP32-P4, ESP32-C5 ESP-Hosted Wi-Fi (`2.12.9`), AXS15260D 6.2-inch display, and ES8389 audio. Entry points are `main/main.cc` and `main/application.cc`, with board support under `main/boards/sila-p4c5-6.2in/`.

On boot, backlight GPIO30 stays off. After submitting the first desktop frame to DPI, the display task waits for at least three frame-done callbacks so the new buffer is cleanly scanned out before restoring the saved backlight brightness.

The default wake word is `"你好小智"` (`CONFIG_USE_AFE_WAKE_WORD=y` + `wn9_nihaoxiaozhi_tts`). The home screen renders a warm-wood studio scene showing local time, date, and weekday, driving the desk clock in sync. Six apps are drawn directly inside the scene and open on tap. 2048, Dino, and Breakout share the wooden-toy visual theme. AI chat switches across 21 static warm-wood robot expressions by mood. The flip clock displays 6-digit `HH:MM:SS` full-screen with date/weekday at the bottom, top-right settings, and three warm palettes. See [UI Documentation](main/ui/README.md).

Legacy weather, perpetual-calendar MQTT services, and almanac HTTP queries (including boot fetch, periodic refresh, and almanac popups) have been removed. Date and weekday are computed locally from system time synced via SNTP; the desktop marks weather as disabled. The stock page keeps local watchlist storage/management, while remote quote fetching and background refresh tasks are removed.

Touch-only interruption mode is enabled by default (`CONFIG_TOUCH_ONLY_INTERRUPTION=y`, disabling device/server AEC): ES8389 captures mono microphone audio at full `+36.5 dB` PGA gain without a playback reference channel, suppressing voice detection during TTS/music playback to eliminate self-interruption. If switching back to on-device AEC in code, the driver retains verified ES8389 anti-clipping settings (`18.5 dB` PGA + `REG0x28=181`), `REG0x73=0x00` to isolate ADCR analog crosstalk, and `FD_HIGH_PERF` always-on dialogue AEC.

Display rendering uses a full-screen RGB888 logical buffer rotated via PPA into the DPI back framebuffer, then swaps scanout address synchronously after two frame-done events. On **ESP-IDF v6.1**, MIPI D-PHY `0x22=0x88` (1–1.5 Gbps analog support) and full-frame `vtotal` underrun interrupts are natively supported while preserving DW-GDMA AXI QoS 15/15 priority and LDO stabilization delays (with `< 6.0.0` conditional compatibility). Touch, provisioning web UI, and clock all share this path.

In the chat view, tapping the expression area, chat area, or status bar clears remaining playback and enters listening mode; tapping during listening/connecting does not re-trigger. The Home button returns to the clock view, and `"你好小智"` wake-word detection stays active in standby.

## Internal SRAM & Wi-Fi Stability Optimizations (v2.6.0 + IDF 6.1)

- **LVGL PSRAM TLSF Pool**: Enables `CONFIG_LV_USE_BUILTIN_MALLOC=y` and `CONFIG_LV_MEM_SIZE_KILOBYTES=4096`, injecting `LV_MEM_POOL_INCLUDE="lvgl_psram_pool.h"` for ESP32-P4 in `main/CMakeLists.txt` so LVGL widgets, styles, fonts, and dynamic expressions allocate out of PSRAM.
- **PSRAM Allocation & Stack Offloading**: Sets `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=1024`, `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=102400`, and `CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=y`, moving `opus_codec` (24 KB), `audio_afe` (8 KB), and two LVGL draw tasks (2×12 KB) to PSRAM. `taskLVGL` (16 KB) stays in internal SRAM to avoid flash-write assertions from NVS UI callbacks, `audio_output` is expanded to 6 KB, C++ exceptions/RTTI are disabled (`CONFIG_COMPILER_CXX_EXCEPTIONS=n`), and boot reset-reason logging + `PANIC_REBOOT_DELAY_SECONDS=2` are enabled. Internal SRAM stays steady at **130–155+ KB**, eliminating `H_SDIO_DRV: mempool OOM`.
- **ESP-Hosted SDIO RPC Stability**: Overrides `SetPowerSaveLevel` to lock `WIFI_PS_NONE` (`PERFORMANCE`) on the USB-C desk device, avoiding repeated `Req_WifiSetPs` transitions. UI timer `wifi.GetRssi()` polling is reduced from 500 ms to first-connect or every 10 s while idle, preventing SDIO RPC stalls during voice sessions.

Alarms and scheduled tasks (second-level countdown, one-shot scheduled reminders, daily alarms, list/delete, NVS persistence, online voice announcements, and offline ringing) are ported and accessible from the top bar of the home screen; see [Reminder Documentation](main/services/reminder/README.md). The notice bar between the alarm icon and Wi-Fi indicator shows activation codes, provisioning, and error alerts (tap for details; hidden when online with no pending alerts).

Unused large fonts and accessors were removed, and periodic mic/AFE probes default off behind `CONFIG_XZ_AUDIO_DIAGNOSTICS`. Dual software draw units use the FreeRTOS backend with corrected stack-unit handling; see [LVGL Rendering Thread Adaptation](main/boards/sila-p4c5-6.2in/LVGL_RENDERING.md).

## ESP32-P4X (ESP32-P4 Silicon v3.x) Notes

Since 2026-09, repository branches target **ESP32-P4X** (ESP32-P4 rev v3.x, tested on v3.2). This branch uses **ESP-IDF v6.1** (v3.x requires ≥ v5.5.3 / v6.0). **v3.x and v1.x firmware are mutually incompatible**:

- `sdkconfig.defaults*` / `sdkconfig`: `CONFIG_ESP32P4_SELECTS_REV_LESS_V3=n`, `CONFIG_ESP32P4_REV_MIN_300=y`, `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400=y` (legacy v1.x boards require `=y` / `REV_MIN_100` / 360 MHz).
- **DSI PHY Clock**: Legacy `MIPI_DSI_PHY_CLK_SRC_DEFAULT` (`PLL_F20M`) aborts on v3.x; `phy_clk_src` is set to `0` for automatic revision-based selection (`v1.x → PLL_F20M`, `v3.x → XTAL`).
- **ESP-Hosted 1-bit SDIO**: P4X boards show D2/D3 readback issues in 4-bit mode; `CONFIG_ESP_HOSTED_SDIO_1_BIT_BUS=y` is enabled with D1=IO15 as interrupt. See `main` branch for C5 first-time SDIO flashing.
- **AXP2101**: Board code no longer disables `DCDC3` (default `0.9V` on P4X). AXP2101 sits on I2C1 (IO28/29) at `0x34` with `AXP_IRQ=IO6`.
- **esp_video** (camera branches): requires `^2.4.1` (≥ 2.2.0) to fix v3.x ISP AWB subwindow errors.

## Build & Verification

Use **ESP-IDF v6.1** (`C:/Espressif/frameworks/esp-idf-v6.1`) with its Python environment (`C:/Espressif/python_env/idf6.1_py3.13_env`), set `IDF_TOOLS_PATH` and `IDF_PYTHON_ENV_PATH`, then run `export.bat` and `idf.py build`. Root `CMakeLists.txt` enables Ninja/CMake response files on Windows to avoid the 32 KB command-line limit across 85 components.

The output binary is `build/xiaozhi.bin`; flash using the exact layout in `build/flasher_args.json` rather than legacy `p4_6_2in_xiaozhi.bin` offsets. ESP32-P4 RTC FAST heap is disabled for WakeNet compatibility.

## Wake-Word & Touch-Interrupt Verification

Field logs on 2026-09-10 confirmed AFE probe fixes and transition to `CONFIG_TOUCH_ONLY_INTERRUPTION=y` (mono ES8389 input, AEC reference disabled). See [Audio Documentation](main/audio/README.md) for implementation details and regression hooks. Real wake-word detection is confirmed by serial `Wake word detected: 你好小智` (captured at `109.750 s` in `.cache/reminder-boot-0910.log`), and touch interruption into listening mode was verified on hardware (`.cache/touch-interrupt-boot-0910.log` at `38.37 s` and `44.905 s`).
