# esp32-MultiBoot-fabgl2 — Multi-Firmware Bootloader & Menu for TTGO VGA32

> **Project Name:** `esp32-MultiBoot-fabgl2` (inspired by GRUB / Limine, designed for TTGO VGA32 + `fabgl2`)
>
> **Goal:** Provide a VGA boot menu on ESP32 that allows selecting a firmware image from an SD card (`/firmware/*.bin`), flashing it on-demand into the `ota_0` partition (only if different from the one already flashed), and rebooting into that firmware—automatically returning to the boot menu on every power-on or hardware reset without requiring any modifications to the target firmwares.

## 1. Target Hardware & Build Constraints

* **Board:** LilyGO TTGO VGA32 (standard ESP32, **4 MB Flash**, VGA output, PS/2 keyboard, MicroSD slot).

* **Framework:** ESP-IDF `v6.1.1` (aligned with the entire analyzed firmware suite).

* **Graphics Library:** `fabgl2` (lightweight text/terminal mode to keep the binary size small).

* **Flash Configuration:** `4MB`, `DIO @ 40 MHz` (compatible with all target firmwares, including those originally built at `80 MHz`).

* **Launcher Size Budget (`factory`):** `< 768 KB` (`0x0C0000`).

## 2. Firmware Suite Analysis (35/37 Compatible)

From the static analysis of the ESP-IDF binaries (`flasher_args.json`, `0xE9` header, and `partition-table.bin`), **35 firmwares are compatible** (all `ESP32`, `4MB`, `DIO`, `ESP-IDF v6.1.1`):

| Metric | Value | Notes | 
| ----- | ----- | ----- | 
| **Largest Binary** | `1461.2 KB` (`PCEmulator.bin`) | Remaining margin in `ota_0`: ~458 KB | 
| **C64 Emulator** | `1326.9 KB` (`esp32-c64-fabgl2.bin`) | No SPIFFS partition required | 
| **Firmwares with SPIFFS** | 8 projects (`PCEmulator`, `VIC20`, `MacEmulator`, `Altair8800`, `MultitaskingCPM`, `FileBrowser`, `ClassicRacer`, `InputBox`) | Require a shared `spiffs` partition to mount | 
| **Excluded (2)** | `TFTTest` (`ESP32-S3`, 16 MB), `DrumMachine` (`3415.8 KB`) | Incompatible with 4 MB ESP32 + launcher | 

## 3. Partition Table (`partitions.csv`)

Final layout for 4 MB flash (`0x400000`), compatible with all 35 target firmwares:

```
# Name,   Type, SubType, Offset,   Size,     Flags
nvs,      data, nvs,     0x009000, 0x005000,
otadata,  data, ota,     0x00E000, 0x002000,
factory,  app,  factory, 0x010000, 0x0C0000,
ota_0,    app,  ota_0,   0x0D0000, 0x1E0000,
spiffs,   data, spiffs,  0x2B0000, 0x150000,

```

* **`nvs` (20 KB):** Shared NVS partition (sufficient for Wi-Fi/BT/app keys and MultiBoot cache metadata).

* **`otadata` (8 KB):** Standard OTA data partition.

* **`factory` (768 KB):** Hosts `esp32-MultiBoot-fabgl2` (VGA menu + SD + OTA).

* **`ota_0` (1920 KB):** Single OTA slot where the selected `.bin` from the SD card is flashed.

* **`spiffs` (1344 KB):** Shared partition for emulators/utilities that mount SPIFFS (`esp_vfs_spiffs_register` dynamically detects the partition size from the partition table). Note: `phy_init` is omitted because all 35 target apps have `CONFIG_ESP_PHY_INIT_DATA_IN_PARTITION` disabled.

## 4. Boot Architecture (GRUB / Limine Flow)

Target firmwares have no awareness of `esp32-MultiBoot-fabgl2`. To guarantee returning to the menu on every power-on or Reset button press, a one-shot handoff magic (`0xFA8B0071`) in the hardware RTC register **`RTC_CNTL_STORE0_REG`** (unused by ROM and ESP-IDF v6.1.1 on ESP32, avoiding RTC slow-mem/ULP conflicts with FabGL2 PS/2) is paired with reset-reason validation (`RESET_REASON_CPU0_SW` / `RESET_REASON_CORE_SW`) inside a custom second-stage bootloader (`bootloader_components/main/bootloader_start.c`):

1. **Cold Boot / Hardware Reset:**

   * The bootloader reads and unconditionally clears `RTC_CNTL_STORE0_REG` to `0`, and checks `esp_rom_get_reset_reason(0)`.

   * Either the reset reason is not a software reset (`RESET_REASON_CPU0_SW` / `RESET_REASON_CORE_SW`) or the register value does not match `0xFA8B0071`.

   * The bootloader forces booting into **`FACTORY_INDEX`** (`esp32-MultiBoot-fabgl2`), ignoring `otadata`.

2. **Boot Menu (`factory`):**

   * Mounts the SD card and reads `/firmware/menu.json` (with fallback to scanning `.bin` files in `/firmware/`).

   * Highlights the last booted firmware (read from NVS) with an optional countdown (e.g., 3 seconds, interruptible by any PS/2 key).

   * Navigation via Up/Down arrows, `Enter` to boot, and optional category filtering.

3. **Cache Check & OTA Flashing:**

   * Before writing to flash, compares `(filename, file_size, crc32)` of the selected `.bin` against the metadata of the last flashed firmware stored in **NVS**.

   * **Cache Hit:** Skips flashing completely (zero flash wear, instant boot).

   * **Cache Miss:** Flashes `/firmware/<file>.bin` into `ota_0` using `esp_ota_begin`, `esp_ota_write` (4–16 KB buffer with VGA progress bar), `esp_ota_end`, then updates NVS metadata.

4. **Target Launch:**

   * Ensures `otadata` points to `ota_0` only if needed (`esp_ota_set_boot_partition`, avoiding unnecessary flash writes).

   * Writes the *magic number* (`0xFA8B0071`) into `RTC_CNTL_STORE0_REG`.

   * Calls `esp_restart()`.

5. **Software Reboot:**

   * The bootloader detects `RESET_REASON_CPU0_SW` (or `RESET_REASON_CORE_SW`) **and** the magic number in `RTC_CNTL_STORE0_REG`, **immediately clears it** (`0x00000000`), and selects `ota_0` (index `0`, automatically falling back to `factory` if `ota_0` is empty/corrupt).

   * On the next hardware reset (`EN`), watchdog reset, or power-cycle, both the reset reason and cleared register ensure the board automatically returns to `esp32-MultiBoot-fabgl2`.

## 5. SD Card Layout & Runtime Metadata

All binaries (**app-only** format, not merged) and the metadata file reside inside the `/firmware` directory on the SD card:

```
/sdcard/
└── firmware/
    ├── menu.json
    ├── esp32-c64-fabgl2.bin
    ├── PCEmulator.bin
    ├── VIC20.bin
    ├── Freedoom.bin
    └── ...

```

### `/firmware/menu.json` Format

Parsed at runtime using a lightweight built-in recursive-descent JSON parser (`menu_parser.c`, zero external dependencies, since `cJSON` is no longer built into ESP-IDF `v6.1.1`):

```
{
  "default_timeout_sec": 20,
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

**Fallback Behavior:**

* If `menu.json` is missing or malformed, `esp32-MultiBoot-fabgl2` automatically scans `/firmware/*.bin` and displays the raw filenames.

* Entries in `menu.json` whose `.bin` file is missing on the SD card are marked as unavailable or hidden.

* Before flashing, always verify that the file size is `<= partition_ota_0->size` (`1920 KB`) and that the first byte matches the ESP32 image magic (`0xE9`).

## 6. Incremental Development Milestones

### Milestone 1 — Bootloader Hook & Partitions

* Configure `partitions.csv` and `sdkconfig.defaults` (`4MB`, `DIO`, `40MHz`).

* Implement the bootloader hook with the `RTC_NOINIT` flag.

* **Verification:** With a test app flashed in `ota_0`, a software reboot from `factory` boots `ota_0`, while pressing the hardware Reset button or power-cycling always returns to `factory`.

### Milestone 2 — SD Card, `menu.json` Parser & OTA Flasher (via Serial)

* Initialize the SD card (standard TTGO VGA32 SPI pinout: `MISO=2`, `MOSI=12`, `CLK=14`, `CS=13`).

* Implement `/firmware/menu.json` parsing (zero-dependency JSON parser) and directory scan fallback.

* Implement `ota_flash_from_sd()` with `0xE9` header validation, NVS cache check (`filename` + `size` + `crc32`), and progress callback.

* **Verification:** Selection and flashing tested via serial console; second boot of the same firmware is instant (cache hit).

### Milestone 3 — Limine-Style VGA UI & PS/2 Keyboard

* Integrate `fabgl2` in lightweight text mode (`VGATextController` or 80x25 `Terminal`) and `PS2Controller` for keyboard input.

* Build the UI: `esp32-MultiBoot-fabgl2` header, scrollable list groupable by `category`, description/version panel, auto-boot countdown, and flashing progress bar.

* **Verification:** Final `esp32-MultiBoot-fabgl2.bin` size `< 768 KB`; smooth navigation and full boot of `esp32-c64-fabgl2.bin` and `PCEmulator.bin`.

### Milestone 4 — PC Tooling (`export_sd.py`)

* Extend the Python script `analyze_fw.py` with an `--export-sd <dest>` option to automatically copy the 35 valid `.bin` files into a `firmware/` directory and generate an initial `menu.json` skeleton populated from `esp_app_desc_t` metadata (`project_name`, `version`).