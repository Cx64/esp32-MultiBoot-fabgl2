# esp32-MultiBoot-fabgl2

[![Target](https://img.shields.io/badge/Target-ESP32%20%2F%20TTGO%20VGA32-success)](https://github.com/LilyGO/TTGO-VGA32)
[![Framework](https://img.shields.io/badge/ESP--IDF-v6.1.1%20%2B%20FabGL2-orange)](https://github.com/fdivitto/FabGL2)
[![Flash](https://img.shields.io/badge/Flash-4%20MB%20DIO%20%40%2040%20MHz-blue)](#flash-partition-layout-partitionscsv)

A GRUB / Limine-inspired multi-firmware VGA bootloader and SD card menu for the **LilyGO TTGO VGA32** (`ESP32`, **4 MB Flash**, no PSRAM required), built on pure **[ESP-IDF v6.1.1](https://github.com/espressif/esp-idf)** and **[FabGL2](https://github.com/fdivitto/FabGL2)**.

**Goal:** Boot directly into a lightweight `80×30` VGA launcher stored in `factory`, browse and select any ESP-IDF firmware `.bin` from `/firmware/` on the MicroSD card with a PS/2 keyboard (or UART serial console), flash it on demand into `ota_0` (skipping the write on NVS cache hits), and reboot into the target firmware—automatically returning to the MultiBoot menu on every power-on or hardware reset (`EN`) **without modifying any target firmware**.

> **Status:** All 4 milestones (custom bootloader + 4 MB partitions, MicroSD OTA flasher with NVS cache, Limine-style VGA + PS/2 UI, and `--export-sd` PC tooling) are implemented and verified on LilyGO TTGO VGA32 hardware. See [esp32_multiboot_fabgl2_architectural_specification.md](esp32_multiboot_fabgl2_architectural_specification.md) for the architectural specification.

<p align="center">
  <img src="images/multiboot_demo.gif" alt="esp32-MultiBoot-fabgl2 live hardware VGA demo on LilyGO TTGO VGA32" width="640"><br>
  <em>Real hardware VGA capture from LilyGO TTGO VGA32 (<code>v0.1.0</code>): Limine-style <code>80&times;30</code> boot menu, category filters, NVS cache hit, and live firmware handoff</em>
</p>

## Features & Boot Architecture

Target firmwares (`esp32-c64-fabgl2`, `PCEmulator`, `VIC20`, `Freedoom`, etc.) have no awareness of `esp32-MultiBoot-fabgl2`. To guarantee returning to the launcher on cold boot or hardware reset while supporting seamless software handoff to `ota_0`, the custom second-stage bootloader (`bootloader_components/main/bootloader_start.c`) combines a hardware RTC register (`RTC_CNTL_STORE0_REG`, unused by ESP32 ROM and ESP-IDF v6.1.1) with `esp_rom_get_reset_reason(0)`:

1. **Cold Boot / Hardware Reset (`EN`) / Watchdog Reset:**
   - The bootloader reads `RTC_CNTL_STORE0_REG` (`MULTIBOOT_RTC_REG`) and **immediately clears it to `0`**.
   - Because the reset reason is not a software reset (`RESET_REASON_CPU0_SW` / `RESET_REASON_CORE_SW`) and/or the magic number (`0xFA8B0071`) is absent, the bootloader ignores `otadata` and forces booting **`FACTORY_INDEX`** (`esp32-MultiBoot-fabgl2`).
2. **VGA Boot Menu (`80×30` Text Mode, Zero PSRAM):**
   - Renders directly into an internal-DRAM text cell map driven by `fabgl::VGATextController` (`640×480 @ 60 Hz`, `FONT_8x16` CP437, 16 colors, ISR on CPU1), leaving full headroom for MicroSD and OTA operations on CPU0 without PSRAM.
   - Verifies (and automatically formats once on first boot) the shared `1344 KB` `spiffs` partition so SPIFFS-based target apps mount `/spiffs` instantaneously without stalling their video/audio drivers.
   - Mounts MicroSD (`/sdcard`), parses `/firmware/menu.json` using a built-in zero-dependency recursive-descent JSON parser (`menu_parser.c`, since `cJSON` is not shipped in ESP-IDF v6.1.1), and falls back automatically to scanning `/firmware/*.bin` with `esp_app_desc_t` metadata peeking.
   - If the NVS-cached firmware is present and available on the SD card, highlights it and starts a configurable auto-boot countdown (`default_timeout_sec`, default `20s`, interruptible by any key).
3. **NVS Cache Check & Single-Pass OTA Flashing:**
   - Validates `0xE9` image magic, `ESP32` chip ID (`0x0000`), and size (`<= 1920 KB`).
   - Compares `(filename, file_size, crc32)` via `esp_rom_crc32_le` against NVS metadata (`last_file`, `last_size`, `last_crc`):
     - **Cache Hit:** Skips flash erase/write completely (zero flash wear, instant boot).
     - **Cache Miss:** Streams the `.bin` into `ota_0` (`8 KB` buffer) with a live VGA CP437 + serial progress bar and persists the updated NVS cache.
4. **One-Shot Target Handoff:**
   - Cleanly stops PS/2 (`PS2Controller::end()`), halts the ULP FSM coprocessor, unmounts MicroSD, updates `otadata` to `ota_0` only when needed (`esp_ota_set_boot_partition`), writes `0xFA8B0071` into `RTC_CNTL_STORE0_REG`, and calls `esp_restart()`.
   - The bootloader sees both a software reset and `0xFA8B0071`, clears the register, and boots `ota_0` (falling back automatically to `factory` if `ota_0` is empty/corrupt).
   - Pressing **Reset (`EN`)** or power-cycling always returns directly to `esp32-MultiBoot-fabgl2`.

## Flash Partition Layout (`partitions.csv`)

Designed for standard **4 MB (`0x400000`)** ESP32 flash configured at `DIO @ 40 MHz` (compatible with 36 target firmwares, including those originally built at `80 MHz`):

| Name | Type | SubType | Offset | Size | Purpose |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `nvs` | `data` | `nvs` | `0x009000` | `0x005000` (20 KB) | Shared NVS storage (Wi-Fi/BT/app settings + MultiBoot cache metadata) |
| `otadata` | `data` | `ota` | `0x00E000` | `0x002000` (8 KB) | Standard OTA selection data |
| `factory` | `app` | `factory` | `0x010000` | `0x0C0000` (768 KB) | `esp32-MultiBoot-fabgl2` launcher (`366.7 KB`, 52% free) |
| `ota_0` | `app` | `ota_0` | `0x0D0000` | `0x1E0000` (1920 KB) | Target firmware slot flashed on demand from MicroSD |
| `spiffs` | `data` | `spiffs` | `0x2B0000` | `0x150000` (1344 KB) | Shared SPIFFS partition for target apps that mount SPIFFS |

> **Note:** `phy_init` is omitted because compatible target firmwares have `CONFIG_ESP_PHY_INIT_DATA_IN_PARTITION` disabled, allowing `nvs` to keep a full `20 KB` allocation.

## Compatible Firmware Suite

Static analysis of 37 ESP-IDF `v6.1.1` builds (captured with `analyze_fw.py` in `apps-fabgl2-report.log` and `esp32-c64-fabgl2-report.log`) confirms **35 out of 37** stock builds—and **36 out of 37** when `DrumMachine` is built with `CONFIG_DRUMMACHINE_SD_KITS=y` (`patches/fabgl2-drummachine-sd-kits.patch`)—are compatible with this layout:

| Metric | Value | Notes |
| :--- | :--- | :--- |
| **Compatible Firmwares** | `36 / 37` (`35 / 37` stock) | All `ESP32`, `4 MB`, `DIO`, `ESP-IDF v6.1.1` |
| **Largest Compatible Binary** | `1461.2 KB` (`PCEmulator.bin`) | Leaves `~458 KB` headroom inside `ota_0` (`1920 KB`) |
| **C64 Emulator** | `1326.9 KB` (`esp32-c64-fabgl2.bin`) | No SPIFFS partition required |
| **DrumMachine (SD Kits)** | `881.8 KB` (`DrumMachine.bin`) | `CONFIG_DRUMMACHINE_SD_KITS=y`; Kit 1 (`FD-16`) in flash, Kits `2..8` loaded into PSRAM from `/DrumMachine/kits/` |
| **SPIFFS-Enabled Apps (8)** | `PCEmulator`, `VIC20`, `MacEmulator`, `Altair8800`, `MultitaskingCPM`, `FileBrowser`, `ClassicRacer`, `InputBox` | Share the `1344 KB` `spiffs` partition |
| **Excluded (1)** | `TFTTest` (`ESP32-S3`, `16 MB`) | Incompatible MCU target (stock `DrumMachine` is `3415.8 KB` without `CONFIG_DRUMMACHINE_SD_KITS=y`) |

## Target Hardware & Pinout

Standard **LilyGO TTGO VGA32** hardware mapping:

| Subsystem | Signal | GPIO | Notes |
| :--- | :--- | :--- | :--- |
| **VGA (RGB222)** | `R1, R0` / `G1, G0` / `B1, B0` | `22, 21` / `19, 18` / `5, 4` | `fabgl::VGATextController` (`640×480 @ 60 Hz`) |
| | `HSync`, `VSync` | `23`, `15` | |
| **PS/2 Port 0 (Keyboard)** | `CLK`, `DATA` | `33`, `32` | ULP FSM coprocessor (`CONFIG_ULP_COPROC_ENABLED=y`) |
| **MicroSD (`SPI2_HOST`)** | `MISO`, `MOSI`, `CLK`, `CS` | `2`, `12`, `14`, `13` | FAT32 LFN mounted at `/sdcard` (`MISO` pull-up enabled) |

## Controls (PS/2 Keyboard & Serial Console)

| Key (PS/2) | Serial Console Equivalent | Action |
| :--- | :--- | :--- |
| **`Up` / `Down`**, **`PgUp` / `PgDn`**, **`Home` / `End`** | Arrow keys / `w`, `s` | Navigate firmware list |
| **`Left` / `Right`**, **`Tab`** | Arrow keys / `a`, `d`, `Tab` | Switch category filter (`All`, `Emulators`, ...) |
| **`Enter`** | `Enter` | Flash (or Cache Hit) and boot selected firmware |
| **`Esc`** / any key | `Esc` / any key | Cancel active auto-boot countdown |
| **`F5`** | `m` | Remount MicroSD and reload `/firmware/` |
| **`Delete`** | `c` | Clear NVS OTA cache |
| — | `b` / `f` / `r` / `i` | Boot current `ota_0` / force-try `ota_0` / SW reset / print status |

## Preparing the MicroSD Card (`analyze_fw.py --export-sd`)

Use `analyze_fw.py` to inspect ESP-IDF build directories or automatically copy all compatible app `.bin` images into `<dest>/firmware/` and generate `menu.json` from `esp_app_desc_t` metadata (`project_name`, `version`, `idf_ver`):

```bash
# Analyze one or more build directories
python3 analyze_fw.py /path/to/esp32-c64-fabgl2/build /path/to/FabGL2/apps

# Export compatible binaries and generate /firmware/menu.json on your SD card
python3 analyze_fw.py --export-sd /media/user/SDCARD --timeout 20 \
  /path/to/esp32-c64-fabgl2/build /path/to/FabGL2/apps

# Or regenerate menu.json directly from the .bin files already on your SD card
python3 analyze_fw.py --reindex-sd /media/user/SDCARD --timeout 20
```

`esp32-MultiBoot-fabgl2` itself, non-ESP32 targets (e.g., ESP32-S3), >4 MB builds, and binaries exceeding `1920 KB` (`0x1E0000`) are automatically excluded.

<details>
<summary><strong>Generated SD card layout &amp; <code>/firmware/menu.json</code> format</strong></summary>

```text
/sdcard/
└── firmware/
    ├── menu.json
    ├── esp32-c64-fabgl2.bin
    ├── PCEmulator.bin
    ├── VIC20.bin
    ├── Freedoom.bin
    └── ...
```

```json
{
  "default_timeout_sec": 20,
  "entries": [
    {
      "id": "esp32-c64-fabgl2",
      "name": "esp32-c64-fabgl2",
      "category": "Emulators",
      "file": "esp32-c64-fabgl2.bin",
      "version": "0.19.2",
      "description": "esp32-c64-fabgl2 (1326.9 KB, IDF v6.1.1)"
    }
  ]
}
```

</details>

## Building & Flashing

### Prerequisites
- **ESP-IDF `v6.1.1`** installed and activated (`source /opt/esp-idf/export.sh`)
- Sibling `FabGL2` repository at `../FabGL2`

### Build, Flash & Monitor

```bash
cd esp32-MultiBoot-fabgl2
source /opt/esp-idf/export.sh
idf.py set-target esp32
idf.py build

# Verify custom bootloader & binary metrics
strings build/bootloader/bootloader.bin | grep "MultiBoot"
python3 analyze_fw.py build

# Flash to TTGO VGA32 and open serial monitor
idf.py -p /dev/ttyUSB0 flash monitor
```

## Repository Structure

```text
esp32-MultiBoot-fabgl2/
├── CMakeLists.txt
├── partitions.csv
├── sdkconfig.defaults
├── version.txt
├── common/
│   └── multiboot_rtc.h
├── bootloader_components/
│   └── main/
│       ├── CMakeLists.txt
│       └── bootloader_start.c
├── main/
│   ├── CMakeLists.txt
│   ├── main.c
│   ├── sd_storage.h / sd_storage.c
│   ├── menu_model.h / menu_parser.c
│   ├── ota_flasher.h / ota_flasher.c
│   └── vga_ui.h / vga_ui.cpp
├── images/
│   └── multiboot_demo.gif
├── patches/
│   ├── fabgl2-vga-force-60hz.patch / -issue.md
│   ├── fabgl2-ps2-mouse-phy-recovery.patch / -issue.md
│   └── fabgl2-drummachine-sd-kits.patch / -issue.md
├── analyze_fw.py
├── apps-fabgl2-report.log
├── esp32-c64-fabgl2-report.log
└── esp32_multiboot_fabgl2_architectural_specification.md
```

## Included FabGL2 Patches

The [`patches/`](patches) directory contains three independent upstream-ready patches (with corresponding GitHub issue drafts) for `fdivitto/FabGL2` (verified against `856dcf9` on LilyGO TTGO VGA32 hardware):

- **`fabgl2-vga-force-60hz.patch`**: Adds opt-in `CONFIG_FABGL_VGA_FORCE_60HZ` (`components/fabgl/sdkconfig.vga60hz` + `VGA60HZ=1` in `tools/build_apps.sh`) to remap 70/75 Hz modes to standard 60 Hz timings for budget VGA-to-HDMI converters while preserving logical viewports, plus fixes `Games/ElMuro` to use `getViewPortWidth()` / `getViewPortHeight()` instead of screen height for VSync notification.
- **`fabgl2-ps2-mouse-phy-recovery.patch`**: Adds `PS2Controller::recoverMouse()` (`0xE9` Status Request + thread-safe `Mouse::reset()`) after Wi-Fi/BLE RF initialization (`phy_init`) so PS/2 mice that brownout-reset into *Data Reporting Disabled* automatically resume streaming.
- **`fabgl2-drummachine-sd-kits.patch`**: Adds opt-in `CONFIG_DRUMMACHINE_SD_KITS=y` (`apps/Music/DrumMachine/sdkconfig.sdkits`) to shrink `DrumMachine.bin` from `3415.8 KB` to `881.8 KB` by keeping only Kit 1 (`FD-16`) in flash and lazy-loading Kits `2..8` into PSRAM from `/DrumMachine/kits/<KIT>/<instrument>.wav` (generated via `apps/Music/DrumMachine/tools/export_sd_kits.py`).

*(Note: `analyze_fw.py --export-sd` keeps non-VGA FabGL2 apps in `menu.json` and tags their descriptions with `[NOVGA: CVBS]`, `[NOVGA: Serial]`, or `[NOVGA: TFT]`.)*

## Development Milestones

| Milestone | Scope | Status | Notes |
| :--- | :--- | :--- | :--- |
| **Milestone 1** | Custom 4 MB `partitions.csv`, `RTC_CNTL_STORE0_REG` + reset-reason bootloader, serial test harness | **Done** | Verified on hardware; `bootloader.bin` `25,376 B` (`0x6320`) |
| **Milestone 2** | MicroSD FAT32 LFN (`SPI2_HOST`), zero-dep `menu.json` parser + scan fallback, NVS-cached `ota_0` flasher | **Done** | Verified on hardware; single-pass flash + instant CRC32 Cache Hit |
| **Milestone 3** | Limine-style `80×30` FabGL2 VGA UI (`FONT_8x16`) + PS/2 keyboard, categories, countdown, progress bar | **Done** | Verified on hardware; `366.7 KB` (`factory` 52% free), SPIFFS pre-format & clean ULP halt |
| **Milestone 4** | Extend `analyze_fw.py` with `--export-sd <dest>` to copy valid `.bin` files and generate `menu.json` | **Done** | Verified; filters incompatible/launcher binaries and populates `esp_app_desc_t` |
