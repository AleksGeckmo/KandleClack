# Yiser-J6 Custom Firmware (CFW) — Research & Feasibility Report

**Date:** 2026-12-19  
**Target Hardware:** Yiser-J6 BLE Ring Remote (JieLi **AC6323A** / `BD19` / `AC632N`) mounted in the [Kindle Paperwhite 11th Gen side-button case](https://www.printables.com/model/1963484-kindle-paperwhite-11th-gen-m2l3ek-side-button-case).  
**Hardware Companion Repo:** [AleksGeckmo/yiser-j6-kindle-remote](https://github.com/AleksGeckmo/yiser-j6-kindle-remote) (PCB photos, teardown, wiring, Pico bootstrap, and jl_unpack.py).

> **Security / Privacy Note:** Do **not** commit raw flash backups (`flash_*.bin`), `key_mac` data, MAC addresses, or the chip key to any public repository. Keep them strictly local.
>
> **Implementation Status (2026-12-19 — Completed):** All core capabilities analyzed below have been built, flashed, and hardware-verified as **`KandleClack v1.0.7`** — including **Path 1B wireless BLE OTA** (staging moved to **`0x42000+`** to avoid stock `BTIF` at `0x40000–0x40FFF`), multi-button wake with Wake-and-Send, `PWR_LDO15`, dual-LED feedback (`PB5` blue / `PB6` red charging & low-battery warning), `120 s` disconnected sleep, and live standard BLE Battery Service (`0x180F` / `0x2A19`). See [TECHNICAL_DOCS.md](TECHNICAL_DOCS.md) for the current official reference.

---

## 1. Executive Feasibility Summary

| Capability | Feasibility | Verdict |
| :--- | :--- | :--- |
| **Full Custom Firmware (CFW)** | **Very High (95%+)** | Full JieLi AC63 SDK, LLVM `pi32`/`q32s` toolchain (`C:\JL\pi32\bin\clang.exe`), bit-exact proven image builder (`jl_build_image.py`), and Pico bootloader recovery pipeline are confirmed working on Windows. |
| **Wake from Sleep / Soft-Off via Either Page Button** | **100% Hardware-Supported** | AC6323A (`BD19`) exposes **`MAX_WAKEUP_PORT = 12`** digital wakeup channels (`P3_WKUP_EN0/1`) plus `TCFG_SOFTOFF_WAKEUP_KEY_DRIVER_ENABLE`. All 7 button GPIOs can be armed as falling-edge wakeup sources, with optional wake-and-send press buffering so the first click both wakes and turns the page. |
| **Battery & Efficiency Gains** | **High** | Major upside on the tiny stock **`FL 401012` 30 mAh (0.111 Wh)** LiPo cell via reader-tuned BLE slave latency, two-stage sleep, reduced TX power, stripped unused peripherals/LEDs, and instant single-collection Keyboard HID reporting. |
| **Bluetooth OTA Firmware Updates** | **Very High** *(requires 1 final wired Pico flash first)* | Physical SPI flash is **512 KB (`0x80000`, ID `0xCD7113`)**, and the entire upper **256 KB (`0x40000`–`0x7FFFF`) is completely empty (`0xFF`)**. Compiled `app.bin` is only ~143 KB, enabling either A/B dual-bank OTA or a rock-solid custom staging copier flashed from Windows over Python `bleak`. |

---

## 2. Verified Hardware & Flash Architecture

### SoC, Radio & Power
- **Chip:** JieLi **AC6323A** (QFN20, `BD19` / `AC632N` family, `q32s` architecture, marking `BP3F034-23A4`)
- **Clock & RF:** External 24.000 MHz crystal (`Y1`), PCB meander antenna with matching component `L2`
- **Battery & Charging (confirmed from `board_back.webp`):**
  - Stock LiPo cell: **`FL 401012` 3.7 V, 30 mAh (0.111 Wh)**
  - Rear PCB carries an external SOT-23-5 charging/protection IC (`U2`) next to `B+`/`B-`
  - USB-C receptacle is **charge-only** (data pins are not routed to the AC6323A)
- **Critical PCB Observation — No DC-DC Buck Inductor:** Inspection of `board_front.webp` and `board_back.webp` shows no power buck inductor connected to pin 20 (`SW`), only decoupling capacitors and antenna matching (`L2`). This strongly indicates the hardware requires **`PWR_LDO15`** rather than `PWR_DCDC15` (see Section 3).

### Button GPIO Map (Verified from Stock `app.bin+0x127A6`)
All 7 switches are active-low (`ONE_PORT_TO_LOW`, connected between GPIO and GND):

| Key Index | GPIO | Stock Function | Notes |
| :---: | :---: | :--- | :--- |
| 0 | `PB7` | Up | |
| 1 | `PA7` | Down | |
| 2 | `PA8` | Left | |
| 3 | `PA0` | Right | |
| 4 | `PA1` | Center | |
| 5 | `PA2` | Button 2 | |
| 6 | `PA9` | Button 1 / Power | Also hardware 8 s long-press reset (`RESET PA09_08_0` in stock `isd_config.ini`) |

### Programming Pads & Bootloader Access
- **Pads:** `VBAT` (pin 1), `D-` (pin 11 / `USB0DM`), `D+` (pin 12 / `USB0DP`), `GND`. (Pin 2 is `LDOIN`/`PP0` 5 V from USB-C — leave unconnected during flashing.)
- **Entry Mechanism:** Disconnect battery, power `VBAT` from Pico 2 `GP6`, send USB_KEY `0x16EF` via `pico_usb_key.py` (through 1–1.5 kΩ series resistors on `D+`/`D-`). Chip enumerates as **`BD19 UBOOT1.00`** (`4C4A:3442`).
- **Flash Tool:** `jl-uboot-tool` over PowerShell (`--device \\.\D:`).

### Flash Layout (`stock_flash_dump.bin`, 512 KB, Chip Key `0x<YOUR_CHIP_KEY>`)
Verified non-`0xFF` byte density across the 512 KB SPI NOR flash (`0xCD7113`):

| Address Range | Non-`0xFF` Bytes | Contents |
| :--- | ---: | :--- |
| `0x00000–0x0FFFF` | 62,170 | `0x00000–0x01FFF`: Flash header, **`uboot.boot` (4,831 B — byte-identical to SDK OTA-capable `uboot.boot`, NOT `uboot_no_ota.boot`)**, `isd_config.ini`. `0x02000+`: start of SFC-encrypted app area. |
| `0x10000–0x1FFFF` | 65,148 | Remainder of `app.bin` (133,628 B stock; ~143,332–143,876 B SDK builds) |
| `0x20000–0x2FFFF` | 16,733 | End of `app.bin`, `cfg_tool.bin` (722 B), trailing unaligned `p11_code.bin` (4,096 B low-power coprocessor firmware), start of VM/BTIF |
| `0x30000–0x3FFFF` | 10 | Mostly empty tail; **`0x3F000–0x3FFFF` holds `key_mac` / BT calibration — never overwrite!** |
| `0x40000–0x4FFFF` | **0** | Completely empty (`0xFF`) |
| `0x50000–0x5FFFF` | **0** | Completely empty (`0xFF`) |
| `0x60000–0x6FFFF` | **0** | Completely empty (`0xFF`) |
| `0x70000–0x7FFFF` | **0** | Completely empty (`0xFF`) |

Key layout facts:
- Stock `top_isd_config.ini` specifies `EOFFSET = 0`, `RESET PA09_08_0`, `UPDATE_JUMP`, and `SPI 2_3_0_0`.
- `app_area_head` uses entry address `0x1E00120` and SFC encryption with key `chipkey ^ ((addr - 0x2000) >> 2)` per 32-byte block.
- Stock `app.bin` contains strings confirming it was built from JieLi's `apps/hid/examples/keypage` demo (`Yiser-J6`, `app_keypage`, `ble_hogp`, `charge`, `ota`, `UPDATE-@20220314-$2189ddb`).
- Note that the previous SDK config capped `CONFIG_FLASH_SIZE` at `FLASH_SIZE_256K` (`0x40000`), matching the stock header's `0x3F000` limit — leaving the entire upper 256 KB unused.

---

## 3. Why Previous SDK Builds (`custom1`–`custom6`) Were Abandoned — and How Every Issue Is Solved

Early development initially switched to data-only patching of stock firmware after initial SDK builds appeared dead or unstable. Auditing `fw-AC63_BT_SDK` and the PCB explains every blocker:

1. **Missing `p11_code.bin` (`custom1`–`custom2`):**  
   The original `jl_build_image.py` dropped the trailing, unaligned `p11_code.bin` entry (index `1`) required by the P11 low-power coprocessor at boot. Fixed in `custom3` and current `jl_build_image.py` (verified byte-for-byte against stock firmware).
2. **Board waits for Button 1 hold after battery connect:**  
   Earlier tests didn't instruct holding Button 1 (`PA9`) after switching back from Pico `GP6` to battery power, making valid builds look completely dead. Once discovered on the stock-rebuild control test, the builder/encryption/CRC pipeline was confirmed 100% functional on real hardware.
3. **Power-key race at boot (`custom3`):**  
   `custom3` did not disarm Button 1 during startup, so holding Button 1 to power the chip on immediately triggered `KEY_EVENT_LONG` → `POWER_EVENT_POWER_SOFTOFF`, turning the remote right back off. (`custom6` added `j6_power_key_armed` + a 3 s arming timer, though the user had already pivoted to data patching by then.)
4. **Unspotted hardware mismatch in `board_ac6323a_j6_cfg.h` — `PWR_DCDC15` on an inductorless board:**  
   `board_ac6323a_j6_cfg.h` line 269 left `#define TCFG_LOWPOWER_POWER_SEL PWR_DCDC15` (copied from `board_ac6323a_demo_cfg.h`). By contrast, JieLi's own inductorless/compact board configs (`board_ac6328a_keyfob_cfg.h`, `board_ac6328b_demo_cfg.h`, `board_ac6329c/e/f_demo_cfg.h`, and `board_ac632n_demo_cfg.h`) select **`PWR_LDO15`**. On a board with no buck inductor populated on pin 20 (`SW`), switching into `PWR_DCDC15` risks core-rail collapse/brownout as soon as `board_init()` executes `power_set_mode(TCFG_LOWPOWER_POWER_SEL)`.
5. **Secondary config cleanups needed for release builds:**
   - **Disable `J6_DEBUG_UART`:** Currently set to `1` in `board_ac6323a_j6_cfg.h`, routing UART0 TX onto `IO_PORT_DP` (`D+`). Turn off in normal builds to avoid driving the USB pad and wasting power.
   - **Audit `TCFG_CHARGE_ENABLE` vs external IC `U2`:** `board_back.webp` shows an external SOT-23-5 IC (`U2`) next to the battery pads. Confirm whether `U2` is the battery protection IC (DW01/single-chip protector) or a standalone charger IC before finalizing internal AC6323A charge current settings (`CHARGE_mA_20`).
   - **Fix `CONFIG_RESET_PIN`:** `board_ac6323a_j6_global_build_cfg.h` lists `PB01`, whereas stock `isd_config.ini` uses `PA09` (`RESET PA09_08_0`). Keeping `PA09` matches the physical power/reset button.

---

## 4. Multi-Button Wake from Sleep & Soft-Off (Kindle Button Case)

- **Hardware Capability:** Verified in `include_lib/driver/cpu/bd19/asm/power_interface.h`:
  ```c
  #define MAX_WAKEUP_PORT     12
  #define MAX_WAKEUP_ANA_PORT 3
  ```
- **SDK Reference:** `apps/hid/board/bd19/board_ac6321a_stand_keyboard.c` registers 8 simultaneous digital wakeup ports (`.port[0]` through `.port[7]`).
- **Implementation for Yiser-J6:**
  - Current `board_ac6323a_j6.c` only puts `port0` (`TCFG_IOKEY_POWER_ONE_PORT` = `PA9`) into `wk_param.port[1]`.
  - Add `port_wakeup` entries for the remaining button GPIOs (`PB7`, `PA7`, `PA8`, `PA0`, `PA1`, `PA2`) configured with `pullup_down_enable = ENABLE`, `edge = FALLING_EDGE`, `filter = PORT_FLT_2ms`, and register them in `wk_param.port[]`.
  - `close_gpio()` in `board_ac6323a_j6.c` already calls `port_protect()` for all 7 `TCFG_IOKEY_K0..K6_PORT` pins so their pull-ups stay valid during `softoff`.
- **First-Press "Wake-and-Send" Behavior:**
  - Today on stock firmware, the first press after idle/disconnect is swallowed just waking the remote and reconnecting.
  - With CFW: read the wakeup pin source at boot (`P2M_WKUP_PND` / `TCFG_SOFTOFF_WAKEUP_KEY_DRIVER_ENABLE`), buffer the button that woke the chip, initiate fast directed reconnect advertising (`ADV_DIRECT_IND` / `ADV_DIRECT_IND_LOW`), and automatically emit the queued page-turn HID key once the host re-enables HID notifications.
  - Add a ~5 s TTL expiry so a stale buffered key press is dropped instead of turning a page unexpectedly if the Kindle itself was asleep.
- **Important Scope Clarification:** This wakes the **Yiser-J6 remote** from its own sleep or `softoff` using either page-turn button. A BLE HID peripheral cannot directly wake a suspended Kindle whose own Bluetooth radio is powered down; however, whenever the Kindle is awake and listening, a single press on either case button will wake the remote, reconnect, and turn the page.

---

## 5. Efficiency & Battery-Life Gains (30 mAh LiPo, Kindle Reading Profile)

The stock `FL 401012` cell is only **30 mAh**, so idle radio overhead dominates real-world battery life:

1. **Reader-Optimized BLE Connection Parameters (`apps/hid/modules/bt/ble_hogp.c`):**
   - Current SDK defaults start at `{6, 9, 100, 600}` (7.5–11.25 ms interval) and `{12, 12, 30, 600}` (15 ms interval) — tuned for rapid TikTok swipes or mice.
   - For page turning, request **`30–50 ms` connection interval (`24–40` units of 1.25 ms), Slave Latency = `30–60`, Supervision Timeout = `600` (`6 s`)**.
   - While idle between pages, the radio only checks in ~0.4–0.8× per second (~15–40 µA average → **weeks** of connected standby on 30 mAh), yet outgoing key notifications still fire on the **very next 30–50 ms connection event** (feels instant, zero reconnect delay).
2. **Two-Stage Sleep Strategy:**
   - **Stage 1 (Active Reading):** Stay connected with `SLEEP_EN` + high slave latency while turning pages.
   - **Stage 2 (Deep `softoff`):** Enter ~2–5 µA `softoff` (months of shelf life) after either a configurable idle timeout (e.g., 15–30 min with no presses) or shortly (~20–30 s) after the Kindle disconnects/suspends. Either page button wakes it back up immediately.
3. **RF, CPU & Peripheral Trimming:**
   - Lower BLE TX power (in the side-wing case, the J6 PCB antenna sits millimeters from the Kindle).
   - Keep LEDs completely off during reading (optional brief blink only for pairing/OTA mode).
   - Keep Classic BT/EDR, Audio/DAC, USB OTG, and Debug UART completely disabled (`0`).
   - Emit a single minimal Boot-style Keyboard HID report (no digitizer/mouse/consumer bloat) on press-down or click-only (removing the ~200 ms double-click wait already prototyped in `J6_CLICK_ONLY`).
   - Hook up real battery-voltage percentage reporting via the standard BLE Battery Service (`0x180F` / `get_vbat_percent`).

---

## 6. Bluetooth OTA Firmware Updates — Architecture & Chip-Key Analysis

### Key Prerequisite & Hardware Constraint
- **One final wired Pico flash is required** to install OTA-capable CFW. Although the stock firmware contains generic JieLi SDK strings (`ota`, `ble_app_ota.bin`), the prior BLE scan confirmed no active JieLi OTA GATT service is exposed by the stock Yiser-J6 firmware.
- **Per-Chip Encryption Key (`0x<YOUR_CHIP_KEY>`):** This board has a vendor-programmed chip key (`0x<YOUR_CHIP_KEY>`). Any native JieLi update loader checking keys against a mismatched/unkeyed `.ufw` will reject it with `DEVICE_UPDATE_KEY_ERR`.

### Three Viable OTA Paths (Ranked)

#### Path 1A (Best if Compatible) — True Fail-Safe A/B Dual-Bank OTA via SDK `dual_bank_updata_api` + Python `bleak`
- `cpu/bd19/liba/update.a` already exports `dual_bank_passive_update_init`, `dual_bank_passive_update_exit`, and `dual_bank_update_loop` (declared in `include_lib/update/dual_bank_updata_api.h`).
- Enabling `CONFIG_DOUBLE_BANK_ENABLE = 1` with `FLASH_SIZE = FLASH_SIZE_512K` splits flash into two ~240 KB banks — ample room for a ~143 KB `app.bin`.
- Expose a simple custom BLE GATT service (or reuse `AE30`/`AE01`/`AE02`) backed by `dual_bank_update_write()`, `dual_bank_update_verify()`, and `dual_bank_update_burn_boot_info()`.
- Flash wirelessly from Windows via a ~100-line Python `bleak` script. Power loss or BLE disconnect mid-transfer cannot brick the remote because the active bank stays intact until boot info is flipped.
- *Open verification item:* Test whether stock `uboot.boot` honors `BR22_TWS_DB` dual-bank boot-info switching cleanly with chip key `0x<YOUR_CHIP_KEY>` (note: we already confirmed stock `uboot.boot` is byte-identical to the SDK's OTA-capable `uboot.boot`, 4,831 B).

#### Path 1B (100% Guaranteed Fallback — Zero Bootloader Changes) — Custom BLE Staging to Empty `0x40000`–`0x7BFFF` + RAM-Resident Copier
- Completely bypasses JieLi's `.ufw` format, `BR22_TWS_DB`, and OTA bootloader handoff.
- The running CFW receives pre-encrypted (`0x<YOUR_CHIP_KEY>`, built locally with `jl_build_image.py`) chunks over a custom BLE GATT characteristic into the completely empty upper flash (`0x40000`–`0x7BFFF`).
- Once all bytes arrive, verify full CRC32/SHA check while the firmware is still safely running.
- Only after verification passes, disable IRQs and execute a tiny RAM-resident (`AT(.data_code)`) flash erase/copy routine to mirror `0x40000..` → `0x02000..` and call `cpu_reset()`.
- **Pros:** Works with 100% unmodified stock bootloader (`0x00000–0x01FFF`), no proprietary mobile app, fast (~10–15 s from Windows via Python `bleak`), and retains the Pico bootloader as a hardware safety net.
- **Cons:** Brief non-atomic copy window (~1–2 s) where power loss would require Pico recovery (mitigated by gating OTA on battery level > 3.6 V).

#### Path 2 (Alternative) — Native JieLi RCSP BLE OTA (`CONFIG_APP_OTA_ENABLE = 1`)
- Uses `AE00`/`AE01`/`AE02`, `sdk_tools\BLE OTA升级工具\jl_bt_ota_V1.6.0开发资料.zip` (`JLOTA_V1.4.3_debug.apk`), and custom `.ufw` packaging signed/encrypted for `0x<YOUR_CHIP_KEY>`.
- Note: SDK's `apps/hid/modules/bt/ble_hogp_profile.h` has duplicate `#define ATT_CHARACTERISTIC_ae01_01_VALUE_HANDLE` / `ae02` macros (lines 386–399) when `RCSP_BTMATE_EN` is enabled — must be resolved if used.
- Less convenient than a direct Windows Python `bleak` workflow.

### OTA Entry Safety
Gate OTA mode behind a deliberate physical chord (e.g., holding side power button + a page button, or triple-clicking power) rather than leaving flash-write characteristics permanently unlocked during normal Kindle reading.

---

## 7. Required Toolchain & Companion Assets

- **Compiler / LLVM (pi32 / q32s):** JieLi PI32 toolchain (C:\JL\pi32\bin\clang.exe) + MSYS2 make`r
- **Upstream SDK:** w-AC63_BT_SDK (with irmware/yiser-j6-sdk.patch and irmware/apps/ applied)
- **Image Unpack / Pico Bootstrap Tools:** [AleksGeckmo/yiser-j6-kindle-remote](https://github.com/AleksGeckmo/yiser-j6-kindle-remote) (jl_unpack.py, pico_usb_key.py) and jl-uboot-tool`r
- **Stock Flash Backup:** Your own board's 512 KB SPI flash dump and per-chip encryption key (kept strictly local)

---

## 8. Recommended Phased Roadmap

1. **Phase 1 — Clean Minimal `PWR_LDO15` SDK Build (1 Wired Flash):**
   - Switch `TCFG_LOWPOWER_POWER_SEL` to `PWR_LDO15`, disable `J6_DEBUG_UART`, restore `CONFIG_RESET_PIN` to `PA09`, keep `j6_power_key_armed` boot guard, and audit `U2` charger behavior.
   - Verify boot, BLE HID keyboard output, power button, and USB-C charging on battery.
2. **Phase 2 — Add Wireless BLE OTA (Last Wired Flash!):**
   - Test **Path 1A** (dual-bank via `dual_bank_updata_api` + stock `uboot.boot`) or deploy **Path 1B** (staging at `0x40000+` + RAM-resident copier).
   - Verify end-to-end wireless reflash from Windows using a Python `bleak` uploader script, gated behind a safe button chord.
   - Once verified, **reassemble the Kindle PW11 button case permanently** — no more soldering needed.
3. **Phase 3 — Kindle-Focused Features & Efficiency (All Over BLE OTA):**
   - Enable wakeup from `softoff` on both case page buttons (or all 7 buttons).
   - Implement wake-and-send press buffering with fast directed reconnect + 5 s TTL expiry.
   - Tune BLE connection parameters (`30–50 ms` interval, latency `30–60`, timeout `6 s`), two-stage sleep timeouts, TX power reduction, LED-off silent mode, and Battery Service (`0x180F`) reporting.
   - Validate on Kindle PW11 + KOReader (`kindle-hid-passthrough`).

