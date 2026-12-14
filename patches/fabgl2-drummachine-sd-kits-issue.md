# GitHub Issue Draft for `fdivitto/FabGL2`

> **Suggested Title:**  
> `[Enhancement / Patch] DrumMachine: opt-in CONFIG_DRUMMACHINE_SD_KITS to lazy-load factory kits 2..8 from MicroSD (< 900 KB binary)`

---

### Environment

- **Board:** LilyGO TTGO VGA32 (`ESP32-PICO`, chip rev `v1.0`, 4 MB Flash, 8 MB PSRAM / 4 MB mapped)
- **ESP-IDF:** `v6.1.1`
- **FabGL2 base commit:** `856dcf9` (`main`)

---

### Motivation

By default, `apps/Music/DrumMachine` embeds all 8 factory kits (`FD-16`, `ACOUSTIC`, `TR-808`, `TR-909`, `CR-78`, `LM-1`, `LM-2`, `DMX`) in `main/kit.h`, producing a `~3.4 MB` (`3415.8 KB`) binary that requires the dedicated `3.9 MB` single-app `partitions.csv`.

As a result, `DrumMachine` cannot fit into standard dual-OTA / multi-boot partition layouts on 4 MB ESP32 boards (for example an `ota_0` slot of `1.5–1.9 MB`). Even with external PSRAM on boards like the TTGO VGA32, users cannot run `DrumMachine` alongside OTA or multi-firmware launchers without leaving out kits 2..8 or exceeding flash limits.

---

### Proposed Solution

We prepared a clean, opt-in patch (`fabgl2-drummachine-sd-kits.patch` on top of `856dcf9`, leaving default builds completely unchanged):

1. **Kconfig option (`CONFIG_DRUMMACHINE_SD_KITS`, default `n`) & `sdkconfig.sdkits`:**
   - `apps/Music/DrumMachine/main/Kconfig.projbuild` introduces `CONFIG_DRUMMACHINE_SD_KITS`.
   - `apps/Music/DrumMachine/sdkconfig.sdkits` provides a drop-in defaults fragment (`CONFIG_DRUMMACHINE_SD_KITS=y`).
   - When disabled (`n`, default), `DrumMachine` builds identically to upstream (`~3.4 MB`, all 8 kits in flash).

2. **Compact Flash Image (`~882 KB`) via `#if !CONFIG_DRUMMACHINE_SD_KITS` in `main/kit.h`:**
   - Keeps **Kit 1 (`FD-16`)** embedded in flash so `DrumMachine` always boots and plays immediately even with no MicroSD card inserted.
   - Leaves empty slots in `FactoryKits[8]` for kits `2..8` (`ACOUSTIC`, `TR-808`, `TR-909`, `CR-78`, `LM-1`, `LM-2`, `DMX`) without duplicating any sample arrays.

3. **On-Demand PSRAM Loading + Eviction + Fallback in `main/DrumMachine.cpp`:**
   - `DrumFrame::ensureKitLoaded(k)` lazy-loads `/sdcard/DrumMachine/kits/<KIT>/<instrument>.wav` into PSRAM via `DrumSample::loadWAV()` the first time kit `k` is selected with the `KIT` stepper (or `F4`).
   - `DrumFrame::evictOtherSDKits(k)` releases previously loaded SD kits safely if `DrumSample::loadWAV()` reports `DrumSampleError::OutOfMemory`.
   - Missing kits/files fall back gracefully to `FD-16` and display `*` next to the kit name in the `KIT` stepper (e.g., `KIT 2 ACOUSTIC*`) and `FD-16` in the voice info label.

4. **MicroSD Kit Exporter (`apps/Music/DrumMachine/tools/export_sd_kits.py`):**
   - Standard-library Python 3 helper that extracts the embedded samples directly from `main/kit.h` into `<dest>/DrumMachine/kits/<KIT>/<instrument>.wav` (128 `22050 Hz` 16-bit mono PCM `.wav` files across 8 kits, `~2.9 MB` total; `--only-sd-kits` skips `FD-16`).

---

### Usage

```sh
# 1. Build compact DrumMachine binary (~881.8 KB)
idf.py -C apps/Music/DrumMachine \
  -D "SDKCONFIG_DEFAULTS=apps/Music/DrumMachine/sdkconfig.defaults;apps/Music/DrumMachine/sdkconfig.sdkits" \
  build

# 2. Populate the MicroSD card root with /DrumMachine/kits/<KIT>/*.wav
python3 apps/Music/DrumMachine/tools/export_sd_kits.py /media/user/SDCARD
```

---

### Hardware Verification

Verified on real **LilyGO TTGO VGA32** hardware (`ESP32-PICO` Rev `v1.0`, ESP-IDF `v6.1.1`) booted via `esp32-MultiBoot-fabgl2` (`ota_0` = `1920 KB` max):
- Binary size reduced from **`3415.8 KB`** to **`881.8 KB`** (`0xdc730` bytes).
- Lazy-loading all SD kits (`KIT 2 ACOUSTIC` through `KIT 8 DMX`) via the top-left `KIT` stepper works cleanly.
- `LOAD WAV -> LOAD FOLDER AS KIT`, pattern playback, and stress switching across kits work reliably without audio glitches or lockups.

---

### Patch

Attached / available at `patches/fabgl2-drummachine-sd-kits.patch` (independent of other patches; generated cleanly on `856dcf9`):

```sh
git am --3way fabgl2-drummachine-sd-kits.patch
```
