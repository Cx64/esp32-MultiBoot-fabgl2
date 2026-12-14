# GitHub Issue Draft for `fdivitto/FabGL2`

> **Suggested Title:**  
> `[Feature / Patch] Optional 60 Hz VGA timing remapping (CONFIG_FABGL_VGA_FORCE_60HZ) for VGA-to-HDMI converters + ElMuro viewport fix`

---

### Problem

Many inexpensive VGA-to-HDMI converters (and modern HDMI TVs) only accept standard **60 Hz** VESA/VGA timings (`QVGA_320x240_60Hz`, `VGA_640x480_60Hz`, etc.) and output a black screen / "No Signal" on 70 Hz or 75 Hz VGA modes used by several FabGL2 apps and examples.

Tested on **LilyGO TTGO VGA32** (ESP32-PICO rev v1.0, 4 MB Flash, ESP-IDF v6.1.1) connected to a TV via a budget VGA-to-HDMI converter:

- **75 Hz (`VGA_320x200_75Hz`) — black screen:**
  - `Games/ClassicRacer`
  - `Games/ElMuro`
  - `Games/SpaceInvaders`
  - `LibraryFeatures/CollisionDetection`
  - `LibraryFeatures/DoubleBuffer`
  - `LibraryFeatures/Sprites`
- **70 Hz (`VGA_640x350_70HzAlt1`, `VGA_640x400_70Hz`) — black screen:**
  - `LibraryFeatures/MouseOnScreen`
  - `LibraryFeatures/TerminalCharSet`
  - `Music/Songs`
  - `Music/SoundChipSimulator`
- **60 Hz apps (already worked out of the box):**
  - `PCEmulator`, `MacEmulator`, `VIC20`, `MultitaskingCPM`, `Freedoom`, `AnsiTerminal` (default 60 Hz mode), `FileBrowser`, `NetworkTerminal`, `GraphicalUserInterface`, `SimpleTextTerminalOut`, `Synth`, `Altair8800` (using `VGATextController` -> `VGA_640x480_60Hz`).

Meanwhile, forcing 60 Hz revealed a latent bug in **`Games/ElMuro`**:
- In `ElMuro.cpp`, `drawScanline()` checked `scanLine == DisplayController.getScreenHeight() - 1` to call `vTaskNotifyGiveFromISR()`.
- When `320x200` runs inside a `QVGA_320x240_60Hz` timing with a `320x200` logical viewport, `VGADirectController` invokes the scanline callback only for `scanLine = 0 .. viewPortHeight - 1` (`0 .. 199`), while `getScreenHeight()` returns `240`. As a result, `ulTaskNotifyTake(pdTRUE, portMAX_DELAY)` in `loop()` deadlocked cleanly, freezing gameplay and input.
- `ElMuro.cpp` also used `getScreenWidth()` instead of `getViewPortWidth()` for row fill / horizontal border collision.

---

### Proposed Solution

We prepared a small, strictly opt-in, backward-compatible patch (base `856dcf9` on `main`) split into two commits:

1. **`ElMuro: use viewport dimensions instead of screen dimensions`**
   - Updates `apps/Games/ElMuro/main/ElMuro.cpp` to use `getViewPortWidth()` and `getViewPortHeight()` instead of `getScreenWidth()` / `getScreenHeight()`.
   - Checked all other `VGADirectController` apps in the repository (`Freedoom`, `DirectVGA`); `ElMuro` was the only one using `getScreenHeight()` for the VSync notification trigger.

2. **`VGABaseController: add CONFIG_FABGL_VGA_FORCE_60HZ for 60 Hz VGA2HDMI compatibility`**
   - **`components/fabgl/Kconfig`**: adds `CONFIG_FABGL_VGA_FORCE_60HZ` (`bool`, `depends on IDF_TARGET_ESP32`, `default n`) so default behavior and zero extra RAM/code are completely unchanged unless explicitly enabled.
   - **`components/fabgl/sdkconfig.vga60hz`**: preset snippet (`CONFIG_FABGL_VGA_FORCE_60HZ=y`) following the exact same pattern as `components/fabgl/sdkconfig.bluetooth`.
   - **`components/fabgl/src/dispdrivers/vgabasecontroller.cpp`**: in `VGABaseController::setResolution(char const * modeline, ...)`, when `CONFIG_FABGL_VGA_FORCE_60HZ` is enabled and the parsed refresh rate is `> 63 Hz`, remaps the physical timings to a standard 60 Hz modeline that fits the requested logical viewport (`reqW x reqH`):
     - `<= 320x240` → `QVGA_320x240_60Hz`
     - `<= 640x240` with `scanCount > 1` → `VGA_640x240_60Hz` (preserves `DoubleScan`)
     - `<= 640x480` → `VGA_640x480_60Hz`
     - `<= 800x600` → `SVGA_800x600_60Hz`
     - `<= 1024x768` → `SVGA_1024x768_60Hz`
     - Preserves the requested `(reqW, reqH)` logical viewport and `multiScanBlack` (when `scanCount > 1`), so apps keep their exact canvas/coordinate system and memory footprint.
   - **`tools/build_apps.sh`**: adds optional `VGA60HZ=1` environment variable support (appending `components/fabgl/sdkconfig.vga60hz` to `SDKCONFIG_DEFAULTS` and cleaning stale `sdkconfig` when switching back).
   - **`README.md` & `components/fabgl/README.md`**: documents `sdkconfig.vga60hz` and `VGA60HZ=1` alongside the Bluetooth input section.

---

### Hardware & Build Verification

- **Tested on real TTGO VGA32 + VGA-to-HDMI converter + TV:**
  All previously failing 70/75 Hz apps (`ClassicRacer`, `ElMuro`, `SpaceInvaders`, `CollisionDetection`, `DoubleBuffer`, `Sprites`, `MouseOnScreen`, `TerminalCharSet`, `Songs`, `SoundChipSimulator`) plus `Altair8800`, `HardwareTest`, and `AnsiTerminal` built cleanly with `VGA60HZ=1` (`ESP-IDF v6.1.1`) and now display properly on the converter, including mouse & gameplay on `ElMuro`.
- **Backward compatibility (`CONFIG_FABGL_VGA_FORCE_60HZ=n`):**
  Verified clean build with the option disabled (default).

---

### Patch

Attached / available at `patches/fabgl2-vga-force-60hz.patch` (generated via `git format-patch origin/main --stdout` on `856dcf9`).  
Can be applied to a clean `FabGL2` checkout with:

```sh
git am --3way fabgl2-vga-force-60hz.patch
```

If maintainers are interested, I would be happy to open a PR directly from this branch!
