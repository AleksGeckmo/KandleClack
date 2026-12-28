# Yiser-J6 Studio — Wireless & USB Configurator + AHK v2 Macro App

Razor-sharp HiDPI desktop configurator for **KandleClack (`v2.2.6`)** on **Yiser-J6 (JieLi AC6323A)** boards. Runs a lightweight Python backend (`bleak` for BLE + native Windows `ctypes` for driver-free USB Vendor HID `0xFF02` — **⚠️ USB-C hardware mod required**; stock Yiser-J6 USB-C ports are charge-only) and opens a clean 6-tab dark-slate interface in a frameless Edge/Chromium app window.

## Quick Start

1. Install the single Python dependency (only needed for BLE; USB HID uses pure Windows `ctypes`):
   ```powershell
   pip install bleak
   ```
2. Double-click **`launch_gui.bat`** (or run `python yiser_j6_gui.py`).
3. **Connect over USB** (**⚠️ USB-C hardware mod required** — stock boards are charge-only over USB-C; detected automatically as `usb:0` after soldering `D+`/`D−`) **OR** **triple-click Power (`K5` / `PA2`, or `K6` / `PA9` on wired cases)** to enter 3-min BLE Config / OTA Mode (keeps your Kindle pairing bond untouched).
4. Click **Scan**, select your board, and edit live.

## 6-Tab Interface

1. **`01 Buttons`** — Hardware-verified USB-C-UP layout (`K1` Up, `K3` Left, `K4` Center, `K2` Right, `K0` Down, `K5` Power bottom-left, `K6` Btn 2 bottom-right), Normal (Layer 1) / Layer 2, direct `2×2` button grid with inline modifiers, double/triple-click actions, and quick presets (Kindle, Audio, Arrows).
2. **`02 Combos & Encoder`** — Visual combo flow cards for up to 8 programmable slots (**Hold + Tap Modifier** and **Hold Together** chords) plus optional `QDEC` rotary encoder settings.
3. **`03 Power & Speed`** — Minute-based sleep timers, Wake-and-Send, TX power slider (`0–10`), **Layer Indicator LEDs** toggle (`Blue = Layer 1 / Red = Layer 2`, solid on USB, 2× flash on BT switch), **Smart Instant-Key Latency** & USB HID Mode toggles (`global_flags` bits 5–7), and live timing tuning (`CFG_J6_CFW_TUNING`).
4. **`04 Update & Profiles`** — Live **Bluetooth Device Name** editor (1–24 printable ASCII chars, VM item `49`), wireless BLE or fast USB OTA updater (`≥ 3.50 V` guard, CRC32 preview, live progress bar), saved JSON profiles (`profiles/`), and quick remote actions.
5. **`05 Hardware & Debug`** — 12-pin AC6323A QFN20 GPIO matrix, live 500 ms state monitor, LED pin probes (`12–15`), raw `global_flags` toggles, live 303-byte `j6_cfg_v2_t` hex dump + CRC16-CCITT, and activity log.
6. **`06 Macros (AHK)`** — Integrated **AutoHotkey v2** host macro engine (pure-`ctypes` Windows Core Audio output cycling, mic mute toggle, app/URL launcher, PowerShell commands, text snippets, window controls, custom AHK v2 code, 1-click Bind to Board, and Windows Startup toggle). Requires AutoHotkey v2 (includes a 1-click `winget` installer button).

## Notes

- Runtime files (`studio/macros/`, `studio/profiles/`, `*.pid`) are gitignored so your personal macros and board profiles stay local.
- See [`../docs/MASTER_KNOWLEDGE.md`](../docs/MASTER_KNOWLEDGE.md) for full protocol, pinout, and firmware documentation.
