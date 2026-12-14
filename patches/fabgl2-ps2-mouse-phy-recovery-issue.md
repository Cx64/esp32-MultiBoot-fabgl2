# GitHub Issue Draft for `fdivitto/FabGL2`

> **Suggested Title:**  
> `[Bug / Patch] PS/2 mouse freezes after Wi-Fi / BLE initialization (phy_init) on TTGO VGA32`

---

### Environment

- **Board:** LilyGO TTGO VGA32 (`ESP32-PICO`, chip rev `v1.0`, 4 MB Flash, 8 MB PSRAM)
- **PS/2 wiring:** Keyboard on Port 0 (`GPIO 33/32`), Mouse on Port 1 (`GPIO 26/27`)
- **ESP-IDF:** `v6.1.1`
- **FabGL2 base commit:** `856dcf9` (`main`)

---

### Symptom

On apps that initialize **Wi-Fi** or **BLE** after `PS2Controller.begin(PS2Preset::KeyboardPort0_MousePort1, ...)`:
- **`LibraryFeatures/HardwareTest`**: clicking **Test WiFi** runs `WiFiScanner::scan()`, and as soon as `phy_init` executes, the PS/2 mouse stops responding completely (keyboard on Port 0 keeps working).
- **`Emulators/VIC20`** / **`InputOutput/FileBrowser`**: initializing Wi-Fi locks the PS/2 mouse cursor.
- **`Music/Synth`**: launching `BLEMIDI::begin()` at startup (`nimble_port_init()` → `phy_init`) causes the PS/2 mouse to freeze on boot.

Meanwhile, apps that do **not** trigger `phy_init` (such as `GraphicalUserInterface`) work reliably with the same physical mouse.

---

### Diagnostic Findings & Root Cause

We instrumented `HardwareTest::testWifi()` and `Mouse::mouseUpdateTask()` to dump all ESP32 GPIO 26/27, RTC_IO, SENS, RTC_CNTL interrupt, and ULP Port 1 state registers right before and after `WiFiScanner::scan()`, and observed:

1. **ESP32 registers and ULP Port 1 state remain 100% intact across `phy_init`:**
   - `RTC_IO_PAD_DAC2_REG = 0x80020800`, `RTC_IO_TOUCH_PAD7_REG = 0x42082000`, `IO_MUX_GPIO26_REG = 0x00000800`, `IO_MUX_GPIO27_REG = 0x00000a00` (unchanged)
   - `RTC_GPIO_ENABLE_REG = 0x00000000`, `RTC_GPIO_IN_REG` shows `P1=1/1` idle high (unchanged)
   - `RTC_CNTL_INT_ENA_REG = 0x000000a0`, ULP `p1_en = 1`, `tx = 0`, `rx = 0`, `to = 0` (unchanged)
2. **Yet moving the mouse for 3 seconds produces 0 bytes** (`[MOUSE_RX]` silent) until `PS2Controller::mouse()->reset()` is called.
3. Calling `mouse->reset()` succeeds immediately (`returned 1`) and restores full IntelliMouse 4-byte streaming.

**Root cause:**  
The instantaneous TX calibration current spike during `phy_init` (shared by both Wi-Fi and BLE) causes a brief droop on the 5V USB rail supplying the PS/2 ports, resetting the attached PS/2 mouse microcontroller. Per the PS/2 protocol specification, a mouse powers up / resets into **Data Reporting Disabled** (and standard 3-byte mode), unlike a PS/2 keyboard (which powers up with scanning enabled). Because the ESP32 side stays intact, the mouse silently stops sending packets until the host re-enables reporting / re-negotiates IntelliMouse mode.

*(Note: this is an independent issue from flash/SPI cache timing — re-enabling data reporting via `mouse->reset()` restores full operation permanently.)*

---

### Proposed Fix

We prepared a clean, standalone patch (`fabgl2-ps2-mouse-phy-recovery.patch` on top of `856dcf9`):

1. **`PS2Device::send_cmdStatusRequest(status, resolution, sampleRate)`** (`ps2device.h` / `ps2device.cpp`):
   - Implements PS/2 Status Request (`0xE9`) under `PS2DeviceLock` to query the mouse's live status byte (bit 5 = *Data Reporting Enabled*).
2. **Thread-safe `Mouse::reset()` & `Mouse::recover()`** (`mouse.h` / `mouse.cpp`):
   - `Mouse::reset()` now acquires `PS2DeviceLock`, resets `m_mouseType = LegacyMouse`, and drains the trailing `0x00` device ID byte sent after `0xFA 0xAA` inside the lock (preventing `mouseUpdateTask` from misaligning the first movement packet when `reset()` is called after startup).
   - `Mouse::recover()` immediately returns for virtual (BLE) or unavailable mice; for physical mice it queries `0xE9` and, only if Data Reporting Disabled (`(status & 0x20) == 0`) or unresponsive, logs a warning and calls `reset()`.
3. **`PS2Controller::recoverMouse()`** (`ps2controller.h` / `ps2controller.cpp`) hooked right after RF initialization in:
   - `network/netutils.cpp` (`WiFiScanner::scan()`, `WiFiConnection::connect()`)
   - `comdrivers/blemidi.cpp` (`BLEMIDI::begin()`)
   - `comdrivers/blehidhost.cpp` (`BLEHIDHost::begin()`)

---

### Hardware Verification

Verified on real **LilyGO TTGO VGA32** hardware (ESP-IDF `v6.1.1`):
- **`LibraryFeatures/HardwareTest`**: **Test WiFi** scans networks and the PS/2 mouse resumes moving seamlessly immediately afterward.
- **`Music/Synth`**: BLE-MIDI initializes on boot and the PS/2 mouse works immediately from startup.

---

### Patch

Attached / available at `patches/fabgl2-ps2-mouse-phy-recovery.patch` (independent of any VGA timing changes; generated on `856dcf9`):

```sh
git am --3way fabgl2-ps2-mouse-phy-recovery.patch
```
