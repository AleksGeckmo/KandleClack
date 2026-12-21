# KandleClack

**Open-source custom Bluetooth HID firmware (`v1.0.7`) for the Yiser-J6 remote (JieLi AC6323A / `BD19`), tuned for Kindle Paperwhite + KOReader page turning.**

> **Looking for hardware modding instructions?**  
> This repository contains **only the custom firmware (CFW), SDK patch, companion BLE tool, and firmware documentation**.  
> For teardown, wiring, soldering, and initial wired Pico bootstrap/recovery details, see the companion hardware repo: **[AleksGeckmo/yiser-j6-kindle-remote](https://github.com/AleksGeckmo/yiser-j6-kindle-remote)**.  
> For the 3D-printed Kindle Paperwhite 11th Gen side-button case, see **[Printables](https://www.printables.com/model/1963484-kindle-paperwhite-11th-gen-m2l3ek-side-button-case)**.

## What KandleClack Does
- **Wireless Bluetooth OTA Updates:** Update firmware over BLE directly from Windows with `tools/j6_tool.py` (no soldering, no phone app required).
- **Wake-and-Send from Deep Sleep:** Any button wakes the remote from `softoff`, and the first press automatically sends its page-turn key once reconnected.
- **Dual-Button Hold-to-Sleep (`v1.0.7`):** Hold **Left (`PA8`) + Right (`PA0`)** together for ~1.5 s to put the remote into deep sleep with no stray page turn (single clicks remain instant).
- **Optimized for the 30 mAh Cell:**
  - Configured for **`PWR_LDO15`** (matching the inductorless PCB instead of `PWR_DCDC15`)
  - Reader-tuned BLE timing (`30–50 ms` interval, slave latency `35`) for instant page turns and long standby
  - Configurable idle sleep (default **15 min**) and disconnected sleep (default **2 min**)
  - Adjustable low TX power (default **3 / 10**)
  - Debug UART and SDK debug logging disabled (`app.bin` ~127 KB)
- **Dual-LED Feedback:**
  - **Blue (`PB5`):** `300 ms` wake flash, slow blink every `2 s` while connecting, `150 ms` connect flash then **OFF** while reading, double-blink in PC Config/OTA Mode, `450 ms` flash before manual sleep.
  - **Red (`PB6`):** Solid red while charging over USB-C; double-flash on wake at ≤ 20% battery.
- **Live Battery Reporting:** Standard BLE Battery Service (`0x180F` / `0x2A19`) plus exact voltage/percentage in `j6_tool.py`.
- **Persistent Wireless Config:** Remap short/long presses, sleep timers, Wake-and-Send, and TX power over `AE41`/`AE42` without touching your Kindle Bluetooth pairing.

## Repository Structure
```text
KandleClack/
├── firmware/
│   ├── apps/hid/board/bd19/              # Custom AC6323A Yiser-J6 board config files
│   ├── apps/hid/examples/keyboard/       # j6_cfw.c and j6_cfw.h core firmware
│   └── yiser-j6-sdk.patch                # Minimal diff against upstream fw-AC63_BT_SDK
├── tools/
│   ├── build_cfw.py                      # Build, package, and offline-verify script
│   └── j6_tool.py                        # Wireless BLE config & OTA updater CLI (Python + bleak)
├── docs/
│   ├── TECHNICAL_DOCS.md                 # Flash map, GATT/OTA protocol, changelog, gotchas
│   └── RESEARCH_AND_FEASIBILITY.md       # Hardware/SDK research notes (secrets scrubbed)
├── LICENSE
└── README.md
```

*No prebuilt firmware binaries or board-specific chip keys are published here because JieLi AC6323A flash images are encrypted per board with each remote's own chip key.*

## Everyday Controls
- **Short press** Left / Right / Up / Down / Center / Btn2: sends mapped HID key (default: Arrow keys, Enter, Space).
- **Single tap** Side Power (`PA9`, asleep): wakes remote without sending a key.
- **Hold ~1–2 s** Side Power (`PA9`, awake): `450 ms` blue flash, then deep sleep (`softoff`).
- **Hold ~1.5 s** Left (`PA8`) + Right (`PA0`, awake): `450 ms` blue flash, then deep sleep (`softoff`), without sending a page turn.
- **Triple-click** Side Power (`PA9`): enters **PC Config / OTA Mode** for 3 minutes (disconnects from Kindle and opens `j6_tool.py` access with Kindle bond locked).
- **Hold ~8 s** Side Power (`PA9`): hardware reset.

## Using `j6_tool.py` (Wireless Config & OTA)
Install the single Python dependency:
```powershell
pip install bleak
```
Triple-click Side Power on the remote to enter PC Config / OTA Mode (**do not** pair it in Windows Bluetooth Settings), then run:
```powershell
# Interactive menu
python tools/j6_tool.py

# Check firmware version, battery voltage/percentage, wake source & button map
python tools/j6_tool.py --status

# Update sleep timers or TX power (saved in flash VM across OTA updates)
python tools/j6_tool.py --disconn-sleep 120 --idle-sleep 900 --tx-power 3

# Flash a newly built OTA image wirelessly
python tools/j6_tool.py --ota out/yiser_j6_cfw_ota.bin
```

## Building from Source
1. Clone upstream JieLi **`fw-AC63_BT_SDK`** (commit `fdc018d`, branch with BD19 AC632N HID keyboard example) and install the JieLi PI32 toolchain (`C:\JL\pi32\bin`) plus MSYS2 `make` (`C:\msys64\usr\bin\make.exe`).
2. Copy the files from `firmware/apps/` into your `fw-AC63_BT_SDK/apps/` tree.
3. Apply `firmware/yiser-j6-sdk.patch`:
   ```powershell
   git -C C:\path\to\fw-AC63_BT_SDK apply C:\path\to\KandleClack\firmware\yiser-j6-sdk.patch
   ```
4. Set your local paths via environment variables (or edit `tools/build_cfw.py`):
   ```powershell
   $env:J6_SDK_ROOT   = "C:\path\to\fw-AC63_BT_SDK"
   $env:J6_STOCK_DUMP = "C:\path\to\your_stock_flash_dump.bin"
   $env:J6_UNPACK_PY  = "C:\path\to\yiser-j6-kindle-remote\tools\jl_unpack.py"
   ```
   *(Obtaining your stock flash dump, chip key, and `jl_unpack.py` is documented in [yiser-j6-kindle-remote](https://github.com/AleksGeckmo/yiser-j6-kindle-remote).)*
5. Build and package with **your own board's chip key**:
   ```powershell
   python tools/build_cfw.py --chipkey 0xYOURKEY
   ```
   This produces `out/yiser_j6_cfw_ota.bin` (for wireless OTA) and `out/yiser_j6_cfw_region.bin` (for initial wired bootstrap via Pico). Never commit or share your chip key or full flash dumps.

## Safety Notes
- Stock bootloader (`0x00000–0x01FFF`), `key_mac` (`0x3F000–0x3FFFF`), and `BTIF` (`0x40000–0x40FFF`) are **never modified** by OTA or `yiser_j6_cfw_region.bin`.
- OTA staging uses empty upper flash (`0x42000+`); VM settings and Kindle pairing (`0x30000–0x3EFFF`) survive wireless updates.
- Wireless OTA requires battery voltage **≥ 3.50 V**.

## License
Original KandleClack firmware code, tools, and documentation are released under the [MIT License](LICENSE). Any upstream JieLi SDK files referenced by `firmware/yiser-j6-sdk.patch` remain under their original upstream terms.
