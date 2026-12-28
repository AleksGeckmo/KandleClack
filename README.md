# KandleClack

**Open-source custom Dual-Mode USB + BLE HID firmware (`v2.2.6`) and desktop configurator (`Yiser-J6 Studio`) for the Yiser-J6 remote (JieLi AC6323A / `BD19`) — built for Kindle Paperwhite / KOReader page turning, desk macro pads, and custom enclosures.**

> [!IMPORTANT]
> **AI disclosure:** AI tools (Anthropic's Claude and Google Antigravity / Gemini) were used extensively throughout firmware development, reverse engineering, Yiser-J6 Studio, and documentation. A human did the soldering, hardware testing, CAD enclosures, and design direction.

> **Companion repos & hardware links:**
> - **Teardown, stock-patch legacy repo & Pico wired bootstrap/recovery:** **[AleksGeckmo/yiser-j6-kindle-remote](https://github.com/AleksGeckmo/yiser-j6-kindle-remote)** *(superseded by KandleClack for firmware, kept for hardware/recovery reference and `jl_unpack.py`)*
> - **3D-printed Kindle Paperwhite 11th Gen side-button case:** **[Printables #1963484](https://www.printables.com/model/1963484-kindle-paperwhite-11th-gen-m2l3ek-side-button-case)**

---

> [!WARNING]
> **USB-C hardware mod required for USB features:** Stock Yiser-J6 boards have a **charge-only** USB-C port (`D+`/`D−` are not connected to the chip). All USB HID, USB Studio (`0xFF02`), and USB OTA features require soldering the [optional USB-C data breakout mod](#optional-usb-c-data-breakout-mod). Unmodded boards use Bluetooth (BLE) only — all BLE features and wireless OTA work out of the box.

## What's New in `v2.2.6`

- **Dual-Mode USB + BLE HID\* (`v2.1.0–v2.2.5`) — ⚠️ REQUIRES USB-C HARDWARE MOD:** Unified battery-first firmware with automatic USB-C host detection (`2.5 s` probe window), `usb_iomode(0)` hot-plug PHY reconnect after BLE light sleep, and a driver-free **64 B Vendor HID (`0xFF02`)** channel for instant USB configuration and fast OTA updates. **\*Stock Yiser-J6 boards have a charge-only USB-C port (`D+`/`D−` are not connected to the chip). All USB HID, USB Studio, and USB OTA features require soldering the [optional USB-C data breakout mod](#optional-usb-c-data-breakout-mod) — unmodded boards use Bluetooth (BLE) only, with all BLE features and wireless OTA working out of the box.**
- **Yiser-J6 Studio (`studio/`):** 6-tab dark-slate HiDPI Windows desktop configurator supporting both **native `ctypes` USB Vendor HID (`usb:0`)** and **`bleak` BLE**, live button/layer/combo remapping, rotary encoder config, OTA flashing, and live GPIO diagnostics.
- **Integrated AutoHotkey v2 Host Macros (`06 Macros (AHK)`):** Pure-`ctypes` Windows Core Audio output cycling, mic mute toggle, app/URL launchers, PowerShell commands, text snippets, window controls, custom AHK v2 scripts, and 1-click board binding.
- **Smart Instant-Key Latency (`v2.2.2–v2.2.3`):** `5 ms` scan, `~10–15 ms` debounce, instant press-down for plain keys, `0 ms` post-release wait on non-multi-click keys, toggleable `global_flags` bits 5–7, and live-tunable timing (`CFG_J6_CFW_TUNING = 50`).
- **Layer Indicator LEDs (`v2.2.6`):** Toggleable `J6_GFLAG_LAYER_LEDS = BIT(4)` — **Blue (`PB5`) = Layer 1**, **Red (`PB6`) = Layer 2** (solid on USB taking priority over the charge LED; 2× flash on layer switch over BLE, `0 µA` idle).
- **Live BLE Device Name Editor (`v2.0.6`):** Rename your remote from Studio (`1–24` ASCII chars, persisted in VM item `49`).
- **2 Layers + 8 Combos & Hold+Tap Modifiers (`v2.0.2`):** Order-sensitive `J6_CFLAG_MOD_TAP` chords (e.g., `Hold Left + Tap Right` → `F1`), standard hold-together chords (e.g., `K2 + K3` `1.5 s` → Deep Sleep), and optional `QDEC` rotary encoder support.
- **30 mAh LiPo Optimization (`PWR_LDO15`):** Matches the inductorless PCB, stock `50 mA` CC / `4.222 V` CV charger, charge-only mode (no BLE/blue LED while charging, no `softoff` while 5 V is present), `0 Hz` idle wake timers (`sys_s_hi_timer_add`), true Hi-Z LEDs, and Wake-and-Send from deep sleep.

---

## Repository Structure

```text
KandleClack/
├── firmware/
│   ├── apps/hid/board/bd19/              # Custom AC6323A Yiser-J6 board config files
│   ├── apps/hid/examples/keyboard/       # j6_cfw.c and j6_cfw.h (v2.2.6 engine + RAM OTA)
│   └── yiser-j6-sdk.patch                # Minimal diff against upstream fw-AC63_BT_SDK (fdc018d)
├── studio/
│   ├── yiser_j6_gui.py                   # Yiser-J6 Studio backend (USB HID ctypes + bleak BLE)
│   ├── ahk_manager.py                    # AutoHotkey v2 macro engine & Core Audio COM helper
│   ├── launch_gui.bat                    # One-click Windows launcher
│   ├── ui/index.html                     # 6-tab dark-slate configurator UI
│   └── README.md                         # Studio quick-start & feature guide
├── tools/
│   ├── build_cfw.py                      # Build, package, and offline-verify script
│   └── j6_tool.py                        # Headless wireless BLE config & OTA CLI (Python + bleak)
├── docs/
│   ├── MASTER_KNOWLEDGE.md               # Full pinout, flash map, protocol, changelog & gotchas
│   └── images/usb_c_mod_diagram.png      # Optional 4-pad USB-C data breakout diagram
├── .gitignore
├── LICENSE
└── README.md
```

*No prebuilt firmware binaries or board-specific chip keys are published here because JieLi AC6323A flash images are encrypted per board with each remote's own chip key.*

---

## Everyday Controls (Hardware-Verified, USB-C Facing UP)

Default button layout verified on physical Yiser-J6 PCBs (`v2.0.5+`):

| Button | Pin | Default Action |
| :--- | :---: | :--- |
| **Up** (`K1`) | `PA7` | Up Arrow |
| **Down** (`K0`) | `PB7` | Down Arrow |
| **Left** (`K3`) | `PA0` | Left Arrow |
| **Right** (`K2`) | `PA8` | Right Arrow |
| **Center** (`K4`) | `PA1` | Enter |
| **Power / Btn 1** (`K5`, bottom-left) | `PA2` | Single tap: wake · Hold `1.5 s`: Deep Sleep · Triple-click: **PC Config / OTA Mode** (`3 min`) |
| **Btn 2** (`K6`, bottom-right) | `PA9` | Space · Hold `8 s`: hardware reset · Triple-click: Config/OTA fallback |

**Default combos (`v2.0.5+`):**
- **Hold `Left (K3)` + `Right (K2)` (`1.5 s`):** Deep sleep (`softoff`) with no stray page turn.
- **Hold `Left (K3)` + Tap `Right (K2)`:** `F1` (`0x3A`) — ideal for KOReader brightness up.
- **Hold `Right (K2)` + Tap `Left (K3)`:** `F2` (`0x3B`) — ideal for KOReader brightness down.

---

## Quick Start: Yiser-J6 Studio (Recommended)

```powershell
pip install bleak
```
*(BLE uses `bleak`; USB Vendor HID `0xFF02` uses pure Windows `ctypes` with zero extra drivers or packages.)*

1. Double-click **`studio\launch_gui.bat`** (or run `python studio\yiser_j6_gui.py`).
2. Either **plug in via USB-C** (**⚠️ requires the [USB-C data hardware mod](#optional-usb-c-data-breakout-mod)** — stock ports are charge-only) **or triple-click Power (`K5` / `PA2`)** to enter 3-min BLE Config / OTA Mode. Do **not** pair in Windows Bluetooth Settings for BLE config mode.
3. Click **Scan**, select your board, and edit live across the 6 tabs (**Buttons**, **Combos & Encoder**, **Power & Speed**, **Update & Profiles**, **Hardware & Debug**, **Macros (AHK)**).

### Headless CLI (`tools/j6_tool.py`)

```powershell
python tools/j6_tool.py                       # Interactive menu
python tools/j6_tool.py --status              # Version, battery mV/%, wake source, button map
python tools/j6_tool.py --disconn-sleep 120 --idle-sleep 900 --tx-power 3
python tools/j6_tool.py --ota out/yiser_j6_cfw_ota.bin
```

---

## Optional USB-C Data Breakout Mod

Stock Yiser-J6 USB-C ports are **charge-only** (`D+`/`D−` unconnected). To enable Dual-Mode USB HID and fast driver-free USB Studio configuration/OTA, wire `D+` (`pin 12`), `D−` (`pin 11`), `VBUS → LDOIN`, and `GND` to a USB-C breakout with `5.1 kΩ` CC resistors:

<p align="center">
  <img src="docs/images/usb_c_mod_diagram.png" width="680" alt="Yiser-J6 optional 4-pad USB-C data breakout wiring diagram">
</p>

---

## Building from Source

1. Clone upstream JieLi **`fw-AC63_BT_SDK`** (commit `fdc018d`) and install the JieLi PI32 toolchain (`C:\JL\pi32\bin`) plus MSYS2 `make` (`C:\msys64\usr\bin\make.exe`).
2. Copy the files from `firmware/apps/` into your `fw-AC63_BT_SDK/apps/` tree.
3. Apply `firmware/yiser-j6-sdk.patch`:
   ```powershell
   git -C C:\path\to\fw-AC63_BT_SDK apply C:\path\to\KandleClack\firmware\yiser-j6-sdk.patch
   ```
4. Set your local paths via environment variables:
   ```powershell
   $env:J6_SDK_ROOT   = "C:\path\to\fw-AC63_BT_SDK"
   $env:J6_STOCK_DUMP = "C:\path\to\your_stock_flash_dump.bin"
   $env:J6_UNPACK_PY  = "C:\path\to\yiser-j6-kindle-remote\tools\jl_unpack.py"
   ```
   *(Obtaining your stock flash dump, chip key, and `jl_unpack.py` is documented in [yiser-j6-kindle-remote](https://github.com/AleksGeckmo/yiser-j6-kindle-remote).)*
5. Build, encrypt, pack, and offline-verify using **your own board's chip key**:
   ```powershell
   python tools/build_cfw.py --chipkey 0xYOURKEY
   ```
   Outputs inside `out/`: `yiser_j6_cfw_ota.bin` (wireless BLE / fast USB OTA) and `yiser_j6_cfw_region.bin` (one-time wired Pico flash). **Never commit or share your chip key or raw flash dumps.**

---

## Safety Notes

- Stock bootloader (`0x00000–0x01FFF`), `key_mac` (`0x3F000–0x3FFFF`), and `BTIF` (`0x40000–0x40FFF`) are **never modified**.
- OTA staging uses empty upper flash (`0x42000+`); VM settings (`j6_cfg_v2_t`, BLE name, timing tuning) and Kindle pairing (`0x30000–0x3EFFF`) survive updates.
- Wireless/USB OTA requires battery voltage **≥ 3.50 V**.
- When reflashing a previously paired remote, clear the descriptor cache in Kindle `kindle-hid-passthrough` (or remove & re-pair in Windows).

---

## License

Original KandleClack firmware code, Studio app, tools, and documentation are released under the [MIT License](LICENSE). Any upstream JieLi SDK files referenced by `firmware/yiser-j6-sdk.patch` remain under their original upstream terms.
