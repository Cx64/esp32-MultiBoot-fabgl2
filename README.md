# esp32-MultiBoot-fabgl2

[![Target](https://img.shields.io/badge/Target-ESP32%20%2F%20TTGO%20VGA32-success)](https://github.com/LilyGO/TTGO-VGA32)
[![Framework](https://img.shields.io/badge/ESP--IDF-v6.1.1%20%2B%20FabGL2-orange)](https://github.com/fdivitto/FabGL2)
[![Flash](https://img.shields.io/badge/Flash-4%20MB%20DIO%20%40%2040%20MHz-blue)](#flash-partition-layout-partitionscsv)

A GRUB / Limine-inspired multi-firmware VGA bootloader and SD card menu for the **LilyGO TTGO VGA32** (`ESP32`, **4 MB Flash**), built on pure **[ESP-IDF v6.1.1](https://github.com/espressif/esp-idf)** and **[FabGL2](https://github.com/fdivitto/FabGL2)**.

**Goal:** Boot directly into a lightweight VGA launcher stored in `factory`, select an ESP-IDF firmware `.bin` from `/firmware/` on the MicroSD card, flash it on demand into `ota_0` (skipping the write on cache hits), and reboot into the target firmware—automatically returning to the MultiBoot menu on every power-on or hardware reset (`EN`) **without modifying any target firmware**.

> **Current Status:** **Milestone 1** (custom 4 MB partition table, custom second-stage bootloader with RTC handoff + reset-reason validation, and serial verification app) is implemented and verified. Milestones 2–4 (MicroSD OTA flasher, FabGL2 VGA UI, and `--export-sd` PC tooling) are planned next. See [esp32_multiboot_fabgl2_architectural_specification.md](esp32_multiboot_fabgl2_architectural_specification.md) for the full design specification.

## Boot Architecture

Target firmwares (`esp32-c64-fabgl2`, `PCEmulator`, `VIC20`, `Freedoom`, etc.) have no awareness of `esp32-MultiBoot-fabgl2`. To guarantee returning to the launcher on cold boot or hardware reset while supporting seamless software handoff to `ota_0`, the custom second-stage bootloader (`bootloader_components/main/bootloader_start.c`) combines a hardware RTC register (`RTC_CNTL_STORE0_REG`, unused by ESP32 ROM and ESP-IDF v6.1.1) with `esp_rom_get_reset_reason(0)`:

1. **Cold Boot / Hardware Reset (`EN`) / Watchdog Reset:**
   - The bootloader reads `RTC_CNTL_STORE0_REG` (`MULTIBOOT_RTC_REG`) and **immediately clears it to `0`**.
   - Because the reset reason is not a software reset (`RESET_REASON_CPU0_SW` / `RESET_REASON_CORE_SW`) and/or the magic number (`0xFA8B0071`) is absent, the bootloader ignores `otadata` and forces booting **`FACTORY_INDEX`** (`esp32-MultiBoot-fabgl2`).
2. **Target Firmware Selection & Cache Check *(Milestone 2)*:**
   - Mounts the MicroSD card, loads `/firmware/menu.json` (with directory-scan fallback for `/firmware/*.bin`), and compares `(filename, file_size, crc32)` against NVS metadata.
   - **Cache Hit:** Skips flashing completely (zero flash wear, instant boot).
   - **Cache Miss:** Validates the `0xE9` image header and size (`<= 1920 KB`), then flashes `/firmware/<file>.bin` to `ota_0` via `esp_ota_begin` / `esp_ota_write` / `esp_ota_end`.
3. **One-Shot Target Handoff:**
   - Updates `otadata` to `ota_0` only when needed (`esp_ota_set_boot_partition`), writes `0xFA8B0071` into `RTC_CNTL_STORE0_REG`, and calls `esp_restart()`.
4. **Software Reboot into `ota_0`:**
   - The bootloader sees both a software reset (`RESET_REASON_CPU0_SW` / `RESET_REASON_CORE_SW`) **and** `0xFA8B0071`, clears `RTC_CNTL_STORE0_REG` immediately, and boots `ota_0` (automatically falling back to `factory` if `ota_0` is empty or invalid).
   - Pressing the hardware **Reset (`EN`)** button or power-cycling the board returns directly to `esp32-MultiBoot-fabgl2`.

## Flash Partition Layout (`partitions.csv`)

Designed for standard **4 MB (`0x400000`)** ESP32 flash configured at `DIO @ 40 MHz` (compatible with all 35 target firmwares, including those originally built at `80 MHz`):

| Name | Type | SubType | Offset | Size | Purpose |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `nvs` | `data` | `nvs` | `0x009000` | `0x005000` (20 KB) | Shared NVS storage (Wi-Fi/BT/app settings + MultiBoot cache metadata) |
| `otadata` | `data` | `ota` | `0x00E000` | `0x002000` (8 KB) | Standard OTA selection data |
| `factory` | `app` | `factory` | `0x010000` | `0x0C0000` (768 KB) | `esp32-MultiBoot-fabgl2` launcher |
| `ota_0` | `app` | `ota_0` | `0x0D0000` | `0x1E0000` (1920 KB) | Target firmware slot flashed on demand from MicroSD |
| `spiffs` | `data` | `spiffs` | `0x2B0000` | `0x150000` (1344 KB) | Shared SPIFFS partition for target apps that mount SPIFFS |

> **Note:** `phy_init` is omitted because all 35 compatible target firmwares have `CONFIG_ESP_PHY_INIT_DATA_IN_PARTITION` disabled, allowing `nvs` to keep a full `20 KB` allocation.

## Compatible Firmware Suite

Static analysis of 37 ESP-IDF `v6.1.1` builds (generated with `analyze_fw.py` in `apps-fabgl2-report.log` and `esp32-c64-fabgl2-report.log`) confirms **35 out of 37** firmwares are compatible with this layout:

| Metric | Value | Notes |
| :--- | :--- | :--- |
| **Compatible Firmwares** | `35 / 37` | All `ESP32`, `4 MB`, `DIO`, `ESP-IDF v6.1.1` |
| **Largest Compatible Binary** | `1461.2 KB` (`PCEmulator.bin`) | Leaves `~458 KB` headroom inside `ota_0` (`1920 KB`) |
| **C64 Emulator** | `1326.9 KB` (`esp32-c64-fabgl2.bin`) | No SPIFFS partition required |
| **SPIFFS-Enabled Apps (8)** | `PCEmulator`, `VIC20`, `MacEmulator`, `Altair8800`, `MultitaskingCPM`, `FileBrowser`, `ClassicRacer`, `InputBox` | Share the `1344 KB` `spiffs` partition |
| **Excluded (2)** | `TFTTest` (`ESP32-S3`, `16 MB`), `DrumMachine` (`3415.8 KB`) | Incompatible with 4 MB ESP32 + MultiBoot layout |

## Target Hardware & Pinout

Standard **LilyGO TTGO VGA32** hardware mapping (no PSRAM required by the launcher):

| Subsystem | Signal | GPIO | Notes |
| :--- | :--- | :--- | :--- |
| **VGA (RGB222)** | `R1, R0` / `G1, G0` / `B1, B0` | `22, 21` / `19, 18` / `5, 4` | FabGL2 VGA output (Milestone 3) |
| | `HSync`, `VSync` | `23`, `15` | |
| **PS/2 Port 0 (Keyboard)** | `CLK`, `DATA` | `33`, `32` | Menu navigation (Milestone 3) |
| **MicroSD (`SPI2_HOST`)** | `MISO`, `MOSI`, `CLK`, `CS` | `2`, `12`, `14`, `13` | FAT32 SD slot at `/sdcard` (Milestone 2) |

## Planned SD Card Layout

All **app-only** `.bin` images and optional metadata live in `/firmware` on the MicroSD card:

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

<details>
<summary><strong>Example <code>/firmware/menu.json</code> format (parsed via <code>cJSON</code>, with directory-scan fallback)</strong></summary>

```json
{
  "default_timeout_sec": 3,
  "entries": [
    {
      "id": "c64",
      "name": "Commodore 64 Emulator",
      "category": "Emulators",
      "file": "esp32-c64-fabgl2.bin",
      "version": "0.19.2",
      "description": "C=64 emulator based on FabGL2"
    },
    {
      "id": "pc",
      "name": "IBM PC Emulator",
      "category": "Emulators",
      "file": "PCEmulator.bin",
      "version": "2.0.0",
      "description": "8086/DOS emulator with SD support"
    }
  ]
}
```

</details>

## Build, Flash & Milestone 1 Testing

### Prerequisites
- **ESP-IDF `v6.1.1`** installed and activated (`source /opt/esp-idf/export.sh`)
- Sibling `FabGL2` repository at `../FabGL2` (prepared in `CMakeLists.txt` for Milestone 3 VGA UI)

### Build & Analyze

```bash
cd esp32-MultiBoot-fabgl2
source /opt/esp-idf/export.sh
idf.py set-target esp32
idf.py build

# Verify custom bootloader strings and partition layout
strings build/bootloader/bootloader.bin | grep "MultiBoot"
python3 analyze_fw.py build
```

### Flash & Serial Verification

```bash
idf.py -p /dev/ttyUSB0 flash monitor
```

The Milestone 1 `factory` app prints the partition table, reset reason, `RTC_CNTL_STORE0_REG` state (`0x00000000` after bootloader clear), and `ota_0` image metadata, and provides an interactive serial test console:

- **`[b]`** — Validate `ota_0` image header, write `0xFA8B0071` to `RTC_CNTL_STORE0_REG`, and reboot into `ota_0`.
- **`[f]`** — Force-try booting `ota_0` without app-side validation (tests bootloader fallback to `factory` when `ota_0` is empty).
- **`[r]`** — Plain `esp_restart()` without RTC magic (verifies software resets without magic return to `factory`).
- **`[i]`** — Reprint status & menu.

To test booting a real target firmware in `ota_0`, flash any compatible app-only `.bin` to `0x0D0000`:

```bash
python -m esptool --chip esp32 -p /dev/ttyUSB0 -b 460800 write-flash 0x0D0000 /path/to/esp32-c64-fabgl2.bin
```

Press **`b`** in the serial monitor to launch `ota_0`, then press the hardware **Reset (`EN`)** button or power-cycle the TTGO VGA32 to verify automatic return to `factory`.

## Firmware Analysis Tool (`analyze_fw.py`)

Inspects one or more ESP-IDF `build/` directories (`flasher_args.json`, `0xE9` app header, `esp_app_desc_t`, and `partition-table.bin`) against the `1920 KB` (`0x1E0000`) `ota_0` limit:

```bash
python3 analyze_fw.py /path/to/esp-idf-project/build [/path/to/more/builds ...]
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
│   └── main.c
├── analyze_fw.py
├── apps-fabgl2-report.log
├── esp32-c64-fabgl2-report.log
└── esp32_multiboot_fabgl2_architectural_specification.md
```

## Development Milestones

| Milestone | Scope | Status | Notes |
| :--- | :--- | :--- | :--- |
| **Milestone 1** | Custom 4 MB `partitions.csv`, `RTC_CNTL_STORE0_REG` + reset-reason bootloader, serial verification app | **Done** | Verified build: `150.1 KB` (`factory` 80% free), `bootloader.bin` `25,376 B` (`0x6320`) |
| **Milestone 2** | MicroSD FAT32 mount (`SPI2_HOST`), `/firmware/menu.json` `cJSON` parser + scan fallback, NVS-cached `ota_0` flasher | **Planned** | Cache key: `(filename, size, crc32)` |
| **Milestone 3** | Lightweight FabGL2 VGA text UI + PS/2 keyboard navigation, categories, auto-boot countdown, progress bar | **Planned** | Launcher budget `< 768 KB` |
| **Milestone 4** | Extend `analyze_fw.py` with `--export-sd <dest>` to copy valid `.bin` files and generate `menu.json` | **Planned** | Populates `project_name` & `version` from `esp_app_desc_t` |
