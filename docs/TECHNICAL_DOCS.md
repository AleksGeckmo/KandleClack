# KandleClack Custom Firmware (CFW) — Official Documentation

**Firmware Version:** `v1.0.7`  
**Target Hardware:** Yiser-J6 BLE Ring Remote (JieLi **AC6323A** / `BD19` / `AC632N`, QFN20)  
**Bluetooth Name:** `KandleClack` *(no `(BLE)` suffix)*  
**Hardware Modding Guide:** [AleksGeckmo/yiser-j6-kindle-remote](https://github.com/AleksGeckmo/yiser-j6-kindle-remote)  
**Primary Use Case:** [Kindle Paperwhite 11th Gen side-button case](https://www.printables.com/model/1963484-kindle-paperwhite-11th-gen-m2l3ek-side-button-case) with KOReader / `kindle-hid-passthrough`  
**Last Updated:** 2026-12-21

> **Security Note:** This document intentionally omits device-specific secrets (chip encryption key, Bluetooth MAC address, and raw flash backups). Keep `flash_*.bin` backups, `out/yiser_j6_cfw_full.bin`, and `chipkey.local.txt` strictly local.

---

## 1. Overview

**KandleClack** is a full custom firmware built on the JieLi AC63 Bluetooth SDK (`fw-AC63_BT_SDK`, `yiser-j6` branch) for the Yiser-J6 7-button BLE ring remote. It replaces the stock TikTok-scroller firmware with a reader-focused, wirelessly customizable, OTA-updatable Bluetooth HID keyboard firmware tailored for the tiny stock **30 mAh** LiPo battery.

### Key Capabilities
- **Wireless Bluetooth OTA updates** from Windows via Python (`bleak`) — no more soldering or Pico wiring after the one-time bootstrap flash.
- **Wireless customization** (button remapping, sleep timers, Wake-and-Send toggle, BLE TX power) saved in persistent flash (`VM`) across updates and power cycles.
- **Multi-button wake from deep sleep (`softoff`)** with **Wake-and-Send** so the first click wakes the remote, reconnects, and turns the page.
- **Dual-LED feedback** using the stock **blue (`PB5`)** and **red (`PB6`)** LEDs — completely dark during normal reading.
- **Real live BLE Battery Service (`0x180F` / `0x2A19`)** plus a **low-battery red LED warning** (`≤ 20%`).
- **Optimized power profile** with reader-tuned BLE slave latency, reduced TX power, stripped debug logging/unused peripherals, and two-stage automatic deep sleep.

---

## 2. Controls & LED Behavior

### 2.1 Page & Action Buttons
All 6 action buttons are active-low to `GND` and can wake the remote from deep sleep (`softoff`).

| Key Index | Button | GPIO | Default Short Press | Default Long Press |
| :---: | :--- | :---: | :--- | :--- |
| `0` | **Up** | `PB7` | Up Arrow (`0x52`) | Disabled *(instant click)* |
| `1` | **Down** | `PA7` | Down Arrow (`0x51`) | Disabled *(instant click)* |
| `2` | **Left** *(Kindle case)* | `PA8` | Left Arrow (`0x50`) | Disabled *(instant click)* |
| `3` | **Right** *(Kindle case)* | `PA0` | Right Arrow (`0x4F`) | Disabled *(instant click)* |
| `4` | **Center** | `PA1` | Enter (`0x28`) | Disabled *(instant click)* |
| `5` | **Button 2** | `PA2` | Space (`0x2C`) | Disabled *(instant click)* |

- **Wake-and-Send (`ON` by default):** Pressing any action button while asleep queues that press, wakes the remote, reconnects to the Kindle, waits 150 ms for the HID driver to settle, and sends the key automatically. Queued presses expire after **5 seconds** so a stale press won't fire if the Kindle itself is asleep.
- **Instant-Click vs. Long-Press:** When a button's long-press mapping is `0` (Disabled), clicks fire immediately with zero double-click/hold delay. Assigning a long-press key in `j6_tool.py` enables short/long separation on that button.

### 2.2 Side Power Button (`Key 6`, `PA9`)
- **Single tap (asleep):** Wakes the remote without sending a page turn.
- **Hold (~1–2 s, awake):** Flashes blue for **450 ms**, then enters deep sleep (`softoff`). *(Disarmed for the first 3 seconds after wake/boot or until released once so powering on won't immediately turn the remote off.)*
- **Dual-button hold-to-sleep (Left `PA8` + Right `PA0`, ~1.5 s, awake):** Triggers the same `450 ms` blue flash and deep sleep (`softoff`) without sending a page turn. Polls raw GPIOs every `50 ms` (`30` ticks) with zero added latency to single-button clicks, respects the 3-second post-boot arming guard, ignores during active OTA, and cancels any stale wake key.
- **Triple-click (3 quick taps):** Toggles **PC Config / OTA Mode** for **3 minutes** (disconnects from Kindle, opens up to PC without clearing Kindle pairing). Triple-click again to return to Kindle mode.
- **Hold ~8 s:** Hardware reset (`RESET PA09_08_0` in `isd_config.ini`).

### 2.3 LED Status Indicators
Blue status LED = **`PB5`** (active-high, high-drive). Red charging/warning LED = **`PB6`** (active-high, high-drive).

| State | LED Pattern |
| :--- | :--- |
| **Wake / Cold boot** | 1 clear **blue** flash (`300 ms`) |
| **Low battery on wake (`≤ 20%`)** | 2 quick **red** flashes (`120 ms` on / `120 ms` off) |
| **Awake & waiting to connect** *(paired or unpaired)* | 1 gentle **blue** blink every **2.0 s** |
| **Connected to Kindle** | 1 crisp **blue** flash (`150 ms`), then **100% OFF** while reading |
| **PC Config / OTA Mode (triple-click)** | 3 quick **blue** flashes, then a **double-blink** every **2.5 s** |
| **Manual sleep (hold power)** | 1 longer **blue** flash (`450 ms`), then OFF |
| **USB-C plugged in & charging** | Solid **red** LED until full or unplugged *(auto-sleep paused while charging)* |

---

## 3. Wireless Companion Tool (`j6_tool.py`)

Location: `tools/j6_tool.py`  
Requires Python with `bleak` installed. Connects over the custom `AE41`/`AE42` GATT service **without Windows pairing**, so your Kindle bond stays untouched.

> **Important:** Do **not** click "Pair" on `KandleClack` in Windows Bluetooth Settings — that would replace the Kindle bond. `j6_tool.py` connects directly without pairing.

### Connecting to the Remote from PC
- **Option A (triple-click shortcut):** Triple-click the Side Power button to immediately disconnect from Kindle and enter 3-minute PC Config/OTA Mode (bond-protected).
- **Option B (no power button needed):** Put your Kindle to sleep (or turn off its Bluetooth), tap Left or Right once to wake `KandleClack`. After a 5-second directed reconnect window for the Kindle, it advertises openly for the remainder of the **120-second** disconnected sleep timer.

### Common Commands
```powershell
# Interactive menu (status, button remapping, sleep/TX/Wake-and-Send, OTA, sleep/reset)
python tools/j6_tool.py

# Print live status, battery %, wake source, and button map
python tools/j6_tool.py --status

# Quick wireless config changes (saved permanently to flash VM)
python tools/j6_tool.py --disconn-sleep 120
python tools/j6_tool.py --idle-sleep 900
python tools/j6_tool.py --tx-power 3

# Optional faster scan timeout
python tools/j6_tool.py --status --timeout 10

# Push a firmware update wirelessly over Bluetooth OTA
python tools/j6_tool.py --ota "out\yiser_j6_cfw_ota.bin"
```

---

## 4. Battery, Power Profile & Kindle Compatibility

### Current Power Settings (`v1.0.7`)
- **Power regulator:** `PWR_LDO15` *(required: PCB has no DC-DC buck inductor on SW pin 20)*
- **BLE connection parameters:** `30–50 ms` interval (`24–40 × 1.25 ms`), **slave latency `35`**, supervision timeout `600` (`6 s`) — wakes ~once every `1.05–1.75 s` while idle between pages while keeping clicks immediate.
- **Automatic sleep:**
  - Connected & idle: **`900 s` (15 min)**
  - Disconnected (Kindle asleep): **`120 s` (2 min)** *(updated wirelessly and set as default)*
- **TX power:** **`3 / 10`** (strong inside the Kindle case with low radio draw)
- **Disabled overhead:** Classic BT/EDR, audio/DAC, USB OTG, debug UART (`J6_DEBUG_UART 0`), and SDK debug logging (`CONFIG_RELEASE_ENABLE`).

### Live Battery Reporting
- **Custom channel (`AE41`/`AE42`):** Reports exact voltage (`mV`) and percentage (`%`).
- **Standard BLE Battery Service (`0x180F` / `0x2A19`):** Live percentage callback registered via `le_hogp_regiest_get_battery(get_vbat_percent)`. Standard BLE hosts (Windows, phones, or KOReader plugins supporting `0x180F`) read live battery % and receive notifications every 60 s when the level changes.
- **Note on `kindle-hid-passthrough`:** Standard `kindle-hid-passthrough` forwards HID button events and does not display a BLE battery icon in BT Manager out of the box. The red LED 2-flash warning at `≤ 20%` provides reliable on-device low-battery notice.

### Optional Future Power Tweaks (Not Yet Applied)
- Lower TX power to `1` or `0` wirelessly via `j6_tool.py --tx-power 1` (instant, no OTA needed).
- Shorter connected idle sleep (e.g., `--idle-sleep 300` or `600`).
- Future OTA candidates: higher slave latency (`60–75`), `TCFG_LOWPOWER_BTOSC_DISABLE = 1` (crystal sleep between check-ins), or lowering `VDDIOM` from `3.0 V` to `2.6 V`.

---

## 5. Hardware & Flash Architecture

### Hardware Summary
- **SoC:** JieLi **AC6323A** (QFN20, `BD19` / `AC632N`, `q32s` architecture)
- **Flash:** 512 KB SPI NOR (`0x80000`, JEDEC ID `0xCD7113`), chip-key encrypted app area
- **Battery:** `FL 401012` 3.7 V **30 mAh (0.111 Wh)** LiPo
- **USB-C:** Charge-only (data pins not routed to SoC)
- **Power Regulator:** Inductorless design — must use `PWR_LDO15`
- **LEDs:** Blue on `PB5` (active-high), Red on `PB6` (active-high)

### Flash Memory Map
| Address Range | Size | Contents | OTA Behavior |
| :--- | ---: | :--- | :--- |
| `0x00000–0x01FFF` | 8 KB | Flash header, `uboot.boot`, `isd_config.ini` | **Never touched** |
| `0x02000–0x2279A` | ~130 KB | SFC-encrypted `app.bin` (`127,880 B`), `cfg_tool.bin`, `p11_code.bin` | **Updated by OTA** |
| `0x2279B–0x2EFFF` | ~54 KB | Free headroom before fixed VM | Empty |
| `0x30000–0x3EFFF` | 60 KB | Fixed `VM` (user config `CFG_J6_CFW_CONFIG` + Kindle BLE bond) | **Preserved across OTA** |
| `0x3F000–0x3FFFF` | 4 KB | `key_mac` / BT calibration | **Never touched** |
| `0x40000–0x40FFF` | 4 KB | Stock `BTIF` reserved region | **Never touched** |
| `0x42000–0x7FFFF` | 248 KB | Empty upper flash used as OTA staging area | Written & CRC32-verified before apply |

---

## 6. Wireless BLE OTA Architecture

### Protocol (`AE41` Write-Without-Response / `AE42` Notify)
| Command | ID | Purpose |
| :--- | :---: | :--- |
| `CMD_GET_INFO` | `0x01` | Version, battery mV/%, last wake key, config mode flag, OTA max size/state |
| `CMD_GET_CFG` | `0x02` | Read packed 39-byte `j6_cfg_t` |
| `CMD_SET_CFG` | `0x03` | Write `j6_cfg_t` (CRC16-checked), save to VM, apply immediately |
| `CMD_RESET_CFG` | `0x04` | Restore default config and save to VM |
| `CMD_CTRL` | `0x05` | Control actions (`1`=reboot, `2`=sleep, `3`=exit config mode, `4`=clear bond, `12–15`=LED pin probe) |
| `CMD_OTA_BEGIN` | `0x10` | Magic `J6OT`, total size (`≤ 180 KB`), expected CRC32, battery guard (`≥ 3.50 V`), enables fast BLE mode |
| `CMD_OTA_DATA` | `0x11` | Streams 48-byte chunks into 256-byte RAM page buffer; flushes outside `btstack` via `sys_timeout_add` |
| `CMD_OTA_VERIFY` | `0x12` | Deferred readback CRC32 over staged region `0x42000+` (kicks watchdog) |
| `CMD_OTA_APPLY` | `0x13` | Magic `0xA55A1234`; turns off LEDs and runs RAM-resident copier after 300 ms |

### Safety Guarantees
1. **Zero flash ops inside `btstack`:** Incoming chunks buffer in static `g_ota_page_buf[256]`; erase/write/verify run on deferred timer callbacks so `btstack` never overflows its stack.
2. **100% RAM-resident copier (`j6_ota_apply_ram` + `j6_ram_*`):** Placed in `.volatile_ram_code`, verified by `build_cfw.py` to have **zero calls to XIP flash (`0x1E00000+`)**. Copies `0x42000+` → `0x02000+` using `g_ota_page_buf[256]`, kicks MaskROM `wdt_clr`, then resets via P33 soft-reset.
3. **Critical `norflash_write` 4-arg rule:** JieLi's `norflash_write` declaration requires `(void *device, void *buf, u32 len, u32 offset)` with `NULL` passed as the first arg. Passing 3 arguments causes LTO to shift `r2` to `0` and overwrite the bootloader at `0x00000` (see Section 8).
4. **Power-loss guard:** `CMD_OTA_BEGIN` and `CMD_OTA_APPLY` require battery `≥ 3.50 V`.

---

## 7. Build & Packaging Pipeline

Run `build_cfw.py` from PowerShell:
```powershell
python tools/build_cfw.py --chipkey 0xXXXX
# Or --clean for a full rebuild
```

What `build_cfw.py` does:
1. Compiles `fw-AC63_BT_SDK` (`apps/hid/board/bd19`) using `C:\msys64\usr\bin\make.exe -j4` with `MKDIR=mkdir -p`, `RM=rm -rf`, `RUN_POST_SCRIPT=echo skip_post`.
2. Verifies all `j6_ram_*` and `j6_ota_apply_ram` symbols live in RAM with **zero XIP calls** using `llvm-nm` + `llvm-objdump`.
3. Packs `app.bin` using `llvm-objcopy` + `lz4_packet.exe`.
4. Builds SFC-encrypted images with fixed VM at `0x30000–0x3EFFF` and trailing unaligned `p11_code.bin`.
5. Outputs:
   - `out/yiser_j6_cfw_full.bin` (`524,288 B`) — full backup/inspection image (**keep private**)
   - `out/yiser_j6_cfw_region.bin` (`249,856 B`) — wired Pico flash slice (`0x02000–0x3EFFF`)
   - `out/yiser_j6_cfw_ota.bin` (`135,168 B`) — wireless BLE OTA image
6. Unpacks and verifies all CRCs via `jl_unpack.py`.

### Modified / Added SDK Files (`fw-AC63_BT_SDK`, branch `yiser-j6`)
- `apps/hid/include/app_config.h` — enabled `CONFIG_RELEASE_ENABLE`, disabled `CONFIG_DEBUG_ENABLE` (shrinks `app.bin` by ~20 KB)
- `apps/hid/include/user_cfg_id.h` — added `CFG_J6_CFW_CONFIG` (`48`)
- `apps/hid/board/bd19/board_ac6323a_j6_cfg.h` — `PWR_LDO15`, `J6_DEBUG_UART 0`, `TCFG_SYS_LVD_EN 1`, `TCFG_HID_AUTO_SHUTDOWN_TIME 0`
- `apps/hid/board/bd19/board_ac6323a_j6_global_build_cfg.h` — `CONFIG_RESET_PIN PA09`
- `apps/hid/board/bd19/board_ac6323a_j6.c` — all 7 buttons configured as falling-edge wakeup sources; boot wake-key sampling
- `apps/hid/modules/user_cfg.c` — Bluetooth name set to `"KandleClack"`
- `apps/hid/modules/bt/ble_hogp.c` — reader-tuned connection parameters, `add_ext_name=0` (removes `(BLE)` suffix), config/bond/OTA helpers, connect/disconnect/HID-ready hooks
- `apps/hid/modules/power/app_charge.c` — calls `j6_on_charge_state(1/0)` on charge start/LDOIN/full/close/unplug
- `apps/hid/examples/keyboard/app_keyboard.c` — hooks `j6_cfw_init()` and `j6_cfw_handle_key()`
- `apps/hid/examples/keyboard/j6_cfw.h` & `j6_cfw.c` — core CFW engine (config, key engine, Wake-and-Send, dual LEDs, battery hook, `AE41`/`AE42` protocol, deferred OTA staging, RAM copier)
- `apps/hid/board/bd19/Makefile` — added `j6_cfw.c`

---

## 8. Version History & Key Engineering Lessons

| Version | Flash Method | Highlights / Outcome |
| :--- | :--- | :--- |
| **`v1.0.0`** | Wired (Pico) | First CFW boot confirmed on battery (`PWR_LDO15` fixed inductorless boot). Live `--status` worked. First OTA attempt crashed and silently overwrote flash `0x00000–0x01FFF` (due to 3-arg `norflash_write` mismatch + in-`btstack` flash write). |
| **`v1.0.1`** | Wired (Pico) | Renamed to `KandleClack`, stripped `(BLE)`, added deferred 4 KB RAM buffer & `noinline` ATT handler. Did not boot because `0x00000–0x01FFF` was already corrupted from `v1.0.0` OTA test. |
| **`v1.0.2`** | Wired (Pico) | Reclaimed ~4.8 KB RAM (`4 KB` → `256 B` page buffer, `btstack` stack restored to `768`), switched LED to stock-verified `PB5`. Still blocked by corrupted `0x00000`. |
| **`v1.0.3`** | Wired (Pico) + bootloader restore | Disabled debug logging (`app.bin` shrank to `127 KB`, under stock size & `0x24000`). Discovered & restored corrupted `0x00000–0x01FFF` from stock backup. **Booted immediately as `KandleClack` with blinking blue LED.** Disassembly revealed `norflash_write` shifted args (`r2 = 0`). |
| **`v1.0.4`** | Wired (Pico — final!) | Fixed `norflash_write(NULL, g_ota_page_buf, len, addr)` and verified `r0/r1/r2` in disassembly (`0x42000+`). **First full wireless BLE OTA self-reflash succeeded 100.0%** (`CRC32 = 0x5183B093`). |
| **`v1.0.5`** | **Wireless BLE OTA** | Intuitive dual-LED rules (blue `PB5` wake/searching/connected/config/sleep + solid red `PB6` while charging) and default `disconn_sleep_sec = 120`. OTA succeeded 100.0% (`CRC32 = 0x3D2F7EF9`), settings preserved. |
| **`v1.0.6`** | **Wireless BLE OTA** | Registered live `get_vbat_percent` callback for standard BLE Battery Service (`0x180F` / `0x2A19`) and added 2-flash red LED low-battery warning (`≤ 20%`). OTA succeeded 100.0% (`CRC32 = 0x6E67C014`); live `0x2A19` verified at **`88%`**. |
| **`v1.0.7`** | **Wireless BLE OTA** | Added **dual-button (Left `PA8` + Right `PA0`) `1.5 s` hold-to-sleep** via raw `50 ms` GPIO polling (`30` ticks), reusing `j6_trigger_manual_sleep()` (`450 ms` blue flash → `softoff`), respecting the `3 s` post-boot guard, and swallowing combo events with zero single-click latency. OTA succeeded 100.0% (`CRC32 = 0x8F0EC93C`); status verified at `v1.0.7` (`3.98 V` / `88%`). |

### Critical Gotchas Learned
1. **LTO & SDK function signatures:** Always verify register arguments in `llvm-objdump -d` when calling `extern` flash functions from custom C files (`norflash_write` takes 4 args with `device = NULL` first).
2. **`BTIF` lives at `0x40000–0x40FFF`:** Always keep OTA staging at `0x42000+`.
3. **Never touch `0x00000–0x01FFF` or `0x3F000–0x3FFFF`:** Keep the stock bootloader and `key_mac` calibration untouched.
4. **Pico bootloader recovery:** ROM USB bootloader (`BD19 UBOOT1.00`) still works even if flash `0x00000` is damaged. Never connect Pico `GP6` and the LiPo battery to `VBAT` at the same time.

---

## 9. Related Project Files
- [README.md](../README.md) — Quick-start guide
- [RESEARCH_AND_FEASIBILITY.md](RESEARCH_AND_FEASIBILITY.md) — Initial hardware audit & feasibility report
- [build_cfw.py](../tools/build_cfw.py) — Build, package & offline verification script
- [j6_tool.py](../tools/j6_tool.py) — Windows BLE companion CLI & OTA updater
- [j6_cfw.c](../firmware/apps/hid/examples/keyboard/j6_cfw.c) — Firmware core implementation
- [j6_cfw.h](../firmware/apps/hid/examples/keyboard/j6_cfw.h) — Firmware constants & `j6_cfg_t` schema

