# Yiser-J6 & KandleClack — Master Knowledge Reference

> **Status:** Definitive single-source-of-truth technical manual for the **Yiser-J6 (JieLi AC6323A / BD19 QFN20)** remote hardware, **KandleClack `v2.2.6`** universal dual-mode USB + BLE platform firmware, and **Yiser-J6 Studio** configurator.  
> **Last Updated:** 2026-12-28  
> **Public-Safe Notice:** This document intentionally omits per-device secrets (chip SFC encryption keys, personal BLE MAC addresses, and raw flash backup checksums). Keep those strictly in local-only files such as `chipkey.local.txt`.

---

## 1. Overview & Repository Map

```text
KandleClack/
├── firmware/
│   ├── apps/hid/board/bd19/              # Custom AC6323A Yiser-J6 board config files
│   ├── apps/hid/examples/keyboard/       # j6_cfw.c and j6_cfw.h (v2.2.6 engine + RAM OTA)
│   └── yiser-j6-sdk.patch                # Minimal diff against upstream fw-AC63_BT_SDK (fdc018d)
├── tools/
│   ├── build_cfw.py                      # Builds, encrypts, packs & offline-verifies images
│   └── j6_tool.py                        # Headless BLE CLI configurator / OTA tool
├── studio/                               # Yiser-J6 Studio (HiDPI 6-tab desktop app)
│   ├── yiser_j6_gui.py                   # Python backend (Win ctypes USB HID + bleak BLE)
│   ├── ahk_manager.py                    # AutoHotkey v2 macro generator & Core Audio COM helper
│   ├── launch_gui.bat                    # Studio launcher
│   ├── ui/index.html                     # 6-tab dark-slate configurator UI
│   └── README.md                         # Studio quick-start & tab guide
├── docs/
│   ├── MASTER_KNOWLEDGE.md               # This master technical reference
│   └── images/usb_c_mod_diagram.png      # Optional 4-pad USB-C data breakout diagram
├── .gitignore
├── LICENSE
└── README.md
```

**Companion repositories & models:**
- **Legacy stock-patch, teardown & Pico wired recovery:** [AleksGeckmo/yiser-j6-kindle-remote](https://github.com/AleksGeckmo/yiser-j6-kindle-remote) (`jl_unpack.py`, `pico_usb_key.py`, pad diagrams, hardware photos).
- **3D-printed Kindle Paperwhite 11th Gen side-button case:** [Printables #1963484](https://www.printables.com/model/1963484-kindle-paperwhite-11th-gen-m2l3ek-side-button-case).
- **Upstream SDK:** JieLi `fw-AC63_BT_SDK` (commit `fdc018d`).

---

## 2. Hardware & Silicon Deep Dive

### SoC, Power & Battery
- **MCU:** JieLi **AC6323A** (`BD19` / `AC632N` family, CPU arch `q32s`), **QFN20** package, **`4 Mbit` (`512 KB`) internal SPI NOR flash** (flash ID **`0xCD7113`**).
- **Chip marking & PCB silkscreen:** Marked `BP3F034-23A4`; PCB silkscreen `yiser-J6 V1.x`, `2023-05-30`. (An earlier `AC6923A` guess was wrong — that part is QFN48.)
- **Clock & RF:** `24 MHz` crystal (`BTOSCI`/`BTOSCO`) + PCB antenna (`BT_RF`).
- **Power rails:** `VBAT` `1.8–4.5 V` (~`4.1 V` measured), `LDOIN` `5.1 V` with USB-C plugged in, `VDDIO` `3.3 V` I/O output, `BTAVDD` `1.3 V` core rail.
- **Stock USB-C port is charge-only:** Its data pins are **not** connected to the chip (pin 5 is `VBUS`); flashing/recovery or USB HID mode requires wiring directly to the `D+` (`pin 12`) and `D−` (`pin 11`) test pads (see `docs/images/usb_c_mod_diagram.png`).
- **No DC-DC buck inductor (CRITICAL):** PCB inspection shows **no buck inductor** on pin 20 (`SW`), only decoupling capacitors and antenna matching. Firmware **must** use **`PWR_LDO15`** (`TCFG_LOWPOWER_POWER_SEL = PWR_LDO15`), never `PWR_DCDC15`.
- **Battery:** Stock **`FL 401012` 30 mAh (0.111 Wh)** LiPo cell soldered to `B+`/`B-`; internal charger matches stock `app.bin` byte-for-byte (**`50 mA` CC** / ~`0.25–0.30 W` peak, `20 mA` trickle pre-charge `< 3.0 V`, **`4.222 V`** eFuse-trimmed cutoff, **`10 mA`** termination; `TCFG_CHARGE_ENABLE = 1`, `TCFG_SYS_LVD_EN = 1`, `3.30 V` hard low-voltage shutdown).
- **Dual LEDs (active-high, true Hi-Z when off = 0 µA idle):** `PB5` (Blue status LED), `PB6` (Red charge / low-battery LED). `close_gpio(is_softoff)` protects active LEDs during light sleep so the red charge LED stays solid (zero strobe) and forces them off only on `softoff`.

### Full AC6323A QFN20 Physical Pinout (20 Pins + Exposed `PGND`)
*(Source: AC6323A Datasheet V1.0, confirmed by multimeter on `yiser-J6 V1.x`. Pin 1 = `VBAT`, adjacent to pin 2 = `LDOIN`, counter-clockwise seen from top. Always verify test pads with continuity mode on other board revisions.)*

| Pin | Name | Function / Measured Role on Yiser-J6 |
| :-: | :--- | :--- |
| 1 | `VBAT` | Battery `+`, `1.8–4.5 V` (round test pad, ~4.1 V) |
| 2 | `LDOIN` / `PP0` | `5 V` USB-C charge input (test pad; leave unconnected when flashing via Pico) |
| 3 | `VDDIO` | `3.3 V` I/O rail output |
| 4 | `BTAVDD` | `1.3 V` core rail |
| 5 | `PA9` / `P00` | `K6` **Bottom Right / Btn 2** (pull-up, `ADC8`, stock 8 s HW reset) |
| 6 | `BT_RF` | PCB antenna |
| 7 | `BTOSCI` | `24 MHz` crystal |
| 8 | `BTOSCO` | `24 MHz` crystal |
| 9 | `PA8` | `K2` **Right** (`SPI1 DO A`, `IIC SDA C`, `ADC4`, `UART1 RX C`, `PWM CH1L`) |
| 10 | `PA7` | `K1` **Up** (`SPI1 CLK A`, `IIC SCL C`, `ADC3`, `UART1 TX C`, `PWM CH1H`) |
| 11 | `USB0DM` | USB `D−` test pad (pulldown; `SPI2 DO B`, `IIC SDA A`, `ADC11`, `UART1 RX D`) |
| 12 | `USB0DP` | USB `D+` test pad right next to `D−` (pulldown; `SPI2 CLK B`, `IIC SCL A`, `ADC10`, `UART1 TX D`) |
| 13 | `PA2` | `K5` **Bottom Left / Power (Btn 1)** (`QDEC0_1`, `CAP3`, `UART0 RX C`, `UART1 RTS`) |
| 14 | `PA1` | `K4` Center (`QDEC0_0`, `PWM0`, `ADC0`, `UART0 TX C`, `UART1 CTS`) |
| 15 | `PA0` | `K3` **Left** (`CLKOUT1`, `UART2 TX/RX B`, `PWM CH0H`) |
| 16 | `PB7` | `K0` **Down** (`SPI2 DO A`, `UART2 RX C`) |
| 17 | `PB6` | Red charge LED (`SPI2 CLK A`, `ADC12`, `UART2 TX C`) |
| 18 | `PB5` | Blue status LED (`SPI2 DI A`, `UART1 RX A`, `PWM CH3L`) |
| 19 | `PB4` | Unused QFN leg (`TMR2`, `SPI1 DI B`, `ADC9`, `UART1 TX A`, `PWM CH3H`) |
| 20 | `SW` | DC-DC switch pin (no inductor populated); exposed pad = `PGND` |

### Complete 12-GPIO Pin Matrix (AC6323A QFN20)

| Idx | Pin | QFN20 | Default Role | Alternate Functions / Notes |
| :-: | :--- | :-: | :--- | :--- |
| 0 | `PB7` | Pin 16 | `K0` / **Down** | HV I/O, active-low to GND, wake-enabled |
| 1 | `PA7` | Pin 10 | `K1` / **Up** | Std I/O, `ADC3`, `PWMCH1H`, `IIC_SCL_C`, active-low |
| 2 | `PA8` | Pin 9 | `K2` / **Right** | Std I/O, `ADC4`, `PWMCH1L`, `IIC_SDA_C`, active-low |
| 3 | `PA0` | Pin 15 | `K3` / **Left** | HV I/O, `PWMCH0H`, active-low |
| 4 | `PA1` | Pin 14 | `K4` / Center | Std I/O, **`Q-decoder0_0`**, `ADC0`, `PWM0`, active-low |
| 5 | `PA2` | Pin 13 | `K5` / **Bottom Left (Power / Btn 1)** | Std I/O, **`Q-decoder0_1`**, `CAP3`, active-low |
| 6 | `PA9` | Pin 5 | `K6` / **Bottom Right (Btn 2)** | HV I/O, `ADC8`, stock 8 s HW reset (`RESET PA09_08_0`) |
| 7 | `PB5` | Pin 18 | Blue Status LED | HV I/O, `PWMCH3L`, high-drive |
| 8 | `PB6` | Pin 17 | Red Charge LED | Std I/O, `ADC12`, high-drive |
| 9 | `DM` | Pin 11 | USB D- (Hi-Z / USB PHY) | USB I/O, `IIC_SDA_A`, `ADC11`; protected by `USB_PROTECT` |
| 10 | `DP` | Pin 12 | USB D+ (Hi-Z / USB PHY) | USB I/O, `IIC_SCL_A`, `ADC10`; protected by `USB_PROTECT` |
| 11 | `PB4` | Pin 19 | Unused / Hi-Z (QFN leg) | Std I/O, `Q-decoder2_0`, `ADC9`, `PWMCH3H` |

### Physical Button Layout (USB-C Facing UP, Hardware-Verified)
Verified directly via Studio Live Monitor on physical Yiser-J6 PCBs (`v2.0.5+`):
- Top D-pad: **`K1` (Up / `PA7`)**, **`K3` (Left / `PA0`)**, **`K4` (Center / `PA1`)**, **`K2` (Right / `PA8`)**, **`K0` (Down / `PB7`)**.
- Bottom row: **`K5` (Power / Btn 1 / `PA2`)** is to the **LEFT** of **`K6` (Btn 2 / `PA9`)**.
- *(Earlier docs mistakenly inferred `PA9` was Power from `RESET PA09_08_0` in `top_isd_config.ini`; hardware testing confirmed `K5`/`PA2` is the physical Power button on the bottom-left.)*

---

## 3. Flash Memory Map, Bootloader & Wired Recovery

### Fixed 512 KB Flash Layout (`0x00000–0x7FFFF`)

| Address Range | Size | Purpose | OTA Policy |
| :--- | :---: | :--- | :--- |
| `0x00000–0x01FFF` | 8 KB | Flash header, `uboot.boot`, `isd_config.ini` | **UNTOUCHED** |
| `0x02000–0x2EFFF` | 180 KB | `app.bin` (`0x02120`), `cfg_tool.bin`, `p11_code.bin` | Overwritten by OTA (`J6_OTA_MAX_SIZE = 0x2D000`) |
| `0x30000–0x3EFFF` | 60 KB | `VM` settings (`CFG_J6_CFW_CONFIG = 48`, `NAME = 49`, `TUNING = 50`) & BLE bonds | **PRESERVED** |
| `0x3F000–0x3FFFF` | 4 KB | `key_mac` / RF calibration | **UNTOUCHED** |
| `0x40000–0x40FFF` | 4 KB | Stock `BTIF` reserved area | **UNTOUCHED** |
| `0x42000–0x7FFFF` | 248 KB | Empty upper flash used as OTA staging buffer | Erased/written during OTA staging |

### Stock `top_isd_config.ini`
Contains `SPI 2_3_0_0`, `UTTX PA05`, `UTRX PP00`, **`RESET PA09_08_0`**, `UPDATE_JUMP`, `EOFFSET = 0`.

### JLFS Firmware Format & SFC Encryption
- **Top-level JLFS entries** (32 B flash header at `0x0`, plus `uboot.boot`, `isd_config.ini`, `app_dir_head`, `key_mac`) are each scrambled with JieLi's **ENC** cipher using key **`0xFFFF`** (XOR with a CRC-16/`0x1021` LFSR keystream).
- **Entry struct:** `<HHIIBBH16s>` (`hdr_crc16`, `data_crc16`, `offset`, `size`, `flags`, `reserved`, `index`, `name`). CRC16 uses **poly `0x1021`, init `0`**.
- **App area SFC encryption (`app_dir_head` → flash `0x02000+`):** ENC per 32-byte block with key `chipkey ^ ((addr - 0x2000) >> 2)`. Each chip has its own per-chip 16-bit key (never commit or publish it).
- **`app_area_head`** (offset = entry point `0x1E00120`) contains `app.bin`, `cfg_tool.bin`, `VM`, `PRCT`, `BTIF`; followed (**unaligned, as the last entry, index `1`**) by **`p11_code.bin`** (low-power coprocessor firmware loaded at boot — always preserve it when rebuilding).

### Wired Bootloader Entry & Power Rules (One-Time or Emergency Recovery)
See [AleksGeckmo/yiser-j6-kindle-remote](https://github.com/AleksGeckmo/yiser-j6-kindle-remote) for full pad diagrams, teardown photos, and `pico_usb_key.py`.
- **Power rule (never connect both `GP6` and battery at once!):**
  - **Enter ROM bootloader:** Power from Pico `GP6` (battery unplugged).
  - **Run BLE firmware:** Power from LiPo battery (`GP6` unplugged).
- **USB drive & `jl-uboot-tool`:** Enumerates as **`BD19 UBOOT1.00`** (`4C4A:3442`). **Never let Windows format it.** Always run `jl-uboot-tool` from **PowerShell** and take **two** verified identical 512 KB reads (`0 0x80000`) before writing anything.

---

## 4. Dual-Mode USB + BLE HID & Config Protocol (`v2.2.6`)

> [!WARNING]
> **USB-C hardware mod required for all USB features:** Stock Yiser-J6 USB-C ports are **charge-only** (`D+`/`D−` are not connected to the chip). USB HID, USB Studio (`0xFF02`), and fast USB OTA require soldering the 4-pad USB-C data breakout mod (`docs/images/usb_c_mod_diagram.png`). Unmodded boards use Bluetooth (BLE) only.

### HID Report Descriptor (Keyboard + Consumer Control)
- **Report ID 1 (`8 B`):** `[mod, 0, keycode, 0, 0, 0, 0, 0]` (Keyboard).
- **Report ID 2 (`2 B`):** `[usage_lo, usage_hi]` (Consumer Control: Vol+/−, Mute, Play/Pause, Next/Prev, Brightness+/−).
- **Battery Service:** Standard `0x180F` / `0x2A19` via `le_hogp_regiest_get_battery(get_vbat_percent)`.

### Dual-Mode USB + BLE HID (`v2.1.0–v2.2.5`)
- **Unified battery-first design:** `TCFG_PC_ENABLE = 1`, `TCFG_USB_SLAVE_USER_HID = 1`, `TCFG_OTG_USB_DEV_EN = 0`, 2.5 s host-probe window on USB-C plug-in.
- **Hot-plug PHY reconnect (`v2.2.5`):** Calls `usb_iomode(0);` before `usb_start()` in `j6_usb_try_start()` so plugging USB-C into a PC while connected over BLE reconnects `DP`/`DM` to the USB PHY after `close_gpio(0)` light sleep.
- **Driver-free USB Vendor HID (`v2.2.0`):** `CUSTOM_HID_CLASS` (64 B Vendor HID, Usage Page `0xFF02`) carries the exact same config/name/live/tuning/OTA protocol over USB with zero Zadig/WinUSB drivers and fast `3 ms` OTA pacing.
- **`app_core` dispatch (`v2.2.4`):** USB protocol handling runs on `app_core` (`DEVICE_EVENT_FROM_CUSTOM`) with `systimer` stack bumped `128 → 384` words to prevent stack overflow during VM flash writes.
- **LED/sleep guards (`v2.2.1`):** Guards LED & sleep timer functions with `g_usb_connected` so saving over USB never triggers stray Bluetooth blinks.

### `AE41`/`AE42` (BLE) & `0xFF02` (USB Vendor HID) Opcodes

| Opcode | Name | Request → Response |
| :-: | :--- | :--- |
| `0x01` | `CMD_GET_INFO` | Version, `vbat_mv`, `vbat_pct`, `wake_key`, `cfg_mode`, `ota_max`, `ota_active`, `ota_verified` |
| `0x02–0x03` | `CMD_GET/SET_CFG` | Legacy `v1.0.7` 39-byte `J6CF` config |
| `0x04` | `CMD_RESET_CFG` | Legacy reset (on `v2`, resets to `v2` defaults) |
| `0x05` | `CMD_CTRL` | `1`=reboot, `2`=sleep, `3`=exit cfg, `4`=clear bond, `12–15`=LED probes |
| `0x10` | `CMD_OTA_BEGIN` | `"J6OT"` + `total_u32` + `crc32_u32` (checks `>= 3.50 V`) |
| `0x11` | `CMD_OTA_DATA` | `off_u32` + up to `48 B` chunk (`seq \| 0x80` requests ACK on 256 B page boundary) |
| `0x12` | `CMD_OTA_VERIFY` | Computes CRC32 across staged flash at `0x42000+` |
| `0x13` | `CMD_OTA_APPLY` | Magic `0xA55A1234` → invokes RAM-resident `j6_ota_apply_ram()` |
| `0x20` | `CMD_GET_CFG_V2` | `[off_u16, len_u8 <= 40]` → `[off_u16, data...]` |
| `0x21` | `CMD_SET_CFG_V2` | `[off_u16, data...]` → stages into RAM buffer |
| `0x22` | `CMD_COMMIT_CFG_V2` | Validates CRC16-CCITT, bounds-checks `qdec.pin_a/b`, writes VM, applies live |
| `0x23` | `CMD_GET_GPIO_LIVE` | Returns `[raw_12bit_mask_u16, active_layer_u8, active_combos_u8]` |
| `0x24` | `CMD_SET_GPIO_OUT` | `[pin_idx_u8, level_u8]` (blocked on `DM`/`DP` if `USB_PROTECT` is set) |
| `0x25` | `CMD_GET_CAPS` | `[caps_u32, cfg_size_u16, pins_u8, keys_u8, layers_u8, combos_u8]` |
| `0x26` | `CMD_RESET_CFG_V2` | Restores `v2` power-efficient defaults, saves & applies live |
| `0x27` | `CMD_GET_NAME` | Returns current BLE device name ASCII bytes (`1..24`, VM `CFG_J6_CFW_NAME = 49`) |
| `0x28` | `CMD_SET_NAME` | Saves custom BLE name (`1..24` printable ASCII chars; empty resets to `"KandleClack"`) |
| `0x29` | `CMD_GET_TUNING` | Reads live timing tuning struct (VM `CFG_J6_CFW_TUNING = 50`) |
| `0x2A` | `CMD_SET_TUNING` | Writes live timing tuning struct (`5 ms` scan, debounce, hold/multi-click windows) |

### Packed Config Struct: `j6_cfg_v2_t` = **303 Bytes** (`J6C2`, CRC16-CCITT)

| Block | Size | Details |
| :--- | :---: | :--- |
| `magic`, `version` | 5 B | `0x4A364332` (`"J6C2"`), version `2` |
| `pins[12]` | 36 B | `3 B` × 12: `mode`, `pull`, `flags` (`HD`, `WAKE_EN`, `INVERT`) |
| `keys[2][7]` | 168 B | 2 layers × 7 keys × (`short`, `long`, `double`, `triple` × `3 B` action) |
| `combos[8]` | 64 B | `8 B` × 8: `pin_mask_u16`, `hold_ms_u16`, `flags_u8`, `act` (`3 B`) |
| `qdec` | 11 B | `enable`, `pin_a`, `pin_b`, `steps_per_detent` (`1..16`), `invert_dir`, `cw_act`, `ccw_act` |
| `pwr` | 17 B | `idle_sleep_sec`, `disconn_sleep_sec`, `cfg_mode_timeout_sec`, `low_bat_mv`, `led_search_ms`, `led_cfg_ms`, `combo_poll_ms` (`20..200`), `wake_and_send`, `tx_power` (`0..10`), `led_flags`, `global_flags` |
| `crc16` | 2 B | CRC16-CCITT (`poly 0x1021`, `init 0xFFFF`) over preceding 301 B |

### `global_flags` Bit Definitions (`v2.2.6`)

| Bit | Name | Meaning |
| :-: | :--- | :--- |
| `BIT(0)` | `J6_GFLAG_LONG_REPEAT` | Repeat long-press action while held |
| `BIT(1)` | `J6_GFLAG_SWALLOW_COMBO_WAKE` | Suppress wake key when a combo triggers |
| `BIT(2)` | `J6_GFLAG_AUTO_LAYER_RESET` | Auto-return to Layer 1 on sleep/disconnect |
| `BIT(3)` | `J6_GFLAG_USB_PROTECT` | Block `CMD_SET_GPIO_OUT` on `DM`/`DP` |
| `BIT(4)` | `J6_GFLAG_LAYER_LEDS` | **`v2.2.6`:** Blue = Layer 1, Red = Layer 2 (solid on USB taking priority over charge LED; 2× flash on BT layer switch) |
| `BIT(5)` | `J6_GFLAG_NO_INSTANT_KEY` | Disable press-down instant keys (use click-on-release) |
| `BIT(6)` | `J6_GFLAG_NO_FAST_CLICK` | Keep multi-click wait on all keys |
| `BIT(7)` | `J6_GFLAG_USB_HID_DISABLE` | Disable USB HID mode (charge-only when plugged in) |

---

## 5. Firmware Safety Rules & Release History

### Mandatory OTA Safety Rules
1. **4-arg `norflash_write(NULL, buf, len, addr)`** — never omit the leading `NULL`.
2. **Staging buffer at `0x42000+`** — keeps `0x40000–0x40FFF` (`BTIF`) untouched.
3. **`>= 3.50 V` battery guard** (`J6_OTA_MIN_VBAT_10MV = 350`) on both `OTA_BEGIN` and `OTA_APPLY`.
4. **100% RAM-resident copier:** `j6_ota_apply_ram` and all `j6_ram_*` helpers live in `.volatile_ram_code` with **zero calls to XIP flash (`0x1E00000+`)**.
5. **Protected regions:** `0x00000–0x01FFF` (header/uboot/isd_config) and `0x3F000–0x40FFF` (`key_mac`/BTIF) are never erased or written.
6. **Tiny btstack callback stack:** Static buffers keep `ble_hid_transfer_channel_recieve` stack usage minimal.

### Release & Build History

| Version | `app.bin` | Headroom before `0x30000` | OTA `CRC32` | Notes |
| :--- | :---: | :---: | :---: | :--- |
| `v1.0.7` | `127,880 B` | — | — | Baseline Kindle CFW (`J6CF` 39 B) |
| `v2.0.0` | `130,312 B` | `52,966 B` | `0x0B6AF528` | Universal 303 B `J6C2`, HID Report ID 2 fix, wait-for-release `softoff` |
| `v2.0.2` | `130,920 B` | `52,358 B` | `0xB2A5779B` | Universal `J6_CFLAG_MOD_TAP` Hold + Tap Modifier Creator |
| `v2.0.3` | `131,176 B` | `52,102 B` | `0x83E961DC` | `CHARGE_mA_50` (stock match) + charge-only mode |
| `v2.0.4` | `131,368 B` | `51,910 B` | `0xC76DB457` | Red LED light-sleep strobe fix, no `softoff` on 5 V, `g_bt_ready` guard |
| `v2.0.5` | `131,432 B` | `51,846 B` | `0xE9A5173B` | USB-C-UP mapping (`K5/PA2` Power), `sys_s_hi_timer_add` 0 Hz idle timers, true Hi-Z LEDs |
| `v2.0.6` | `131,880 B` | `51,398 B` | `0x8BE2CA3E` | Live BLE Device Name Editor (`0x27`/`0x28`, VM `49`) |
| `v2.1.0` | — | — | `0xE31B6BB9` | Unified battery-first Dual-Mode USB + BLE HID (`TCFG_PC_ENABLE = 1`, 2.5 s host-probe) |
| `v2.2.0` | — | — | `0xAA124C57` | `CUSTOM_HID_CLASS` 64 B Vendor HID (`0xFF02`) for driver-free USB Studio & fast OTA |
| `v2.2.1` | — | — | `0xC3A70079` | Guarded LED & sleep timers with `g_usb_connected` |
| `v2.2.2` | — | — | `0xF9FA72F7` | Smart Instant-Key Latency (`5 ms` scan, `~10–15 ms` debounce, instant press-down) |
| `v2.2.3` | — | — | `0x07E1D571` | Toggleable `global_flags` bits 5–7 + live tuning (`CFG_J6_CFW_TUNING = 50`, `0x29`/`0x2A`) |
| `v2.2.4` | `141,864 B` | `41,414 B` | `0x2F1C020C` | USB protocol dispatched on `app_core`; `systimer` stack `128 → 384` words |
| `v2.2.5` | `141,896 B` | `41,382 B` | `0xD9FB7BE1` | `usb_iomode(0)` hot-plug USB PHY reconnect fix after BLE light sleep |
| **`v2.2.6` (latest)** | **`142,152 B`** | **`41,126 B`** | **`0xDD7D67A8`** | **Layer Indicator LEDs (`J6_GFLAG_LAYER_LEDS = BIT(4)`): Blue=L1, Red=L2** |

---

## 6. Known Quirks & Kindle / Windows Tips

- **Clear descriptor cache when reflashing a previously paired remote:**
  - **Kindle:** **Settings → Network → BT Manager - HID Passthrough → Debug → Clear descriptor cache**.
  - **Windows:** Remove the Bluetooth device and re-pair so Windows drops the cached old HID report map.
- **`"Handled by: Button Mapper, exclusive"` (REQUIRED):** Leaving it on `"Automatic"` lets KOReader grab keyboard remotes directly and ignore custom mappings.
- **Existing VM config persists across OTA:** Existing remotes keep their saved VM `j6_cfg_v2_t` across updates; click **Reset to Defaults** in Studio on stock rings to pick up new default slots.
- **Keep `D+`/`D−` Hi-Z when idle** during wired Pico flashing to avoid parasitic power preventing clean power-off.

---

## 7. Credits
- **kagaimiq:** `jielie` docs and `jl-uboot-tool` (MIT).
- **JieLi:** Public `fw-AC63_BT_SDK` (`keypage` and `keyboard` examples).
- **zampierilucas:** `kindle-hid-passthrough` and `kindle-button-mapper-rs`.
