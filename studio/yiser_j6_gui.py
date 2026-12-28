"""Yiser-J6 / KandleClack Studio — HiDPI Wireless Configurator & OTA App.

Runs a lightweight local loopback HTTP API + bleak BLE backend and opens a
razor-sharp HiDPI dark-mode web UI in a frameless Microsoft Edge app window.
Zero extra pip packages required beyond bleak.

How to connect:
  Triple-click Side Power (PA9) on the remote to enter 3-min PC Config/OTA Mode.
"""
from __future__ import annotations

import asyncio
import ctypes
from ctypes import wintypes
import json
import os
import re
import shutil
import struct
import subprocess
import tempfile
import threading
import webbrowser
import zlib
from collections import deque
from datetime import datetime
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any
from urllib.parse import urlparse

from bleak import BleakClient, BleakScanner

import ahk_manager

# ---------------------------------------------------------------------------
# Protocol Constants (v1.0.7 + KandleClack v2.0 Universal Platform)
# ---------------------------------------------------------------------------
AE41_UUID = "0000ae41-0000-1000-8000-00805f9b34fb"  # Write Without Response
AE42_UUID = "0000ae42-0000-1000-8000-00805f9b34fb"  # Notify

# v1.0.7 + shared commands
CMD_GET_INFO      = 0x01
CMD_GET_CFG       = 0x02
CMD_SET_CFG       = 0x03
CMD_RESET_CFG     = 0x04
CMD_CTRL          = 0x05
CMD_OTA_BEGIN     = 0x10
CMD_OTA_DATA      = 0x11
CMD_OTA_VERIFY    = 0x12
CMD_OTA_APPLY     = 0x13

# v2.0 platform commands
CMD_GET_CFG_V2    = 0x20
CMD_SET_CFG_V2    = 0x21
CMD_COMMIT_CFG_V2 = 0x22
CMD_GET_GPIO_LIVE = 0x23
CMD_SET_GPIO_OUT  = 0x24
CMD_GET_CAPS      = 0x25
CMD_RESET_CFG_V2  = 0x26
CMD_GET_NAME      = 0x27
CMD_SET_NAME      = 0x28
CMD_GET_TUNING    = 0x29
CMD_SET_TUNING    = 0x2A

STATUS_NAMES = {
    0: "OK",
    1: "Bad length",
    2: "Bad parameter",
    3: "Bad state",
    4: "Battery too low (<3.50V) — charge remote first!",
    5: "Flash error",
    6: "CRC mismatch",
}

CFG_FMT = "<IB6B6B6B6BHHBBBBH"  # 39 bytes packed (matches j6_cfg_t v1)
CFG_MAGIC = 0x4A364346

CFG_V2_MAGIC = 0x4A364332  # "J6C2"
CFG_V2_VERSION = 2
CFG_V2_SIZE = 303
CFG_V2_CHUNK = 40
J6_PIN_COUNT = 12
J6_KEY_COUNT = 7
J6_LAYER_COUNT = 2
J6_MAX_COMBOS = 8

# Action types
ACT_NONE = 0
ACT_KEY = 1
ACT_CONSUMER = 2
ACT_SYS = 3

# System actions
SYS_NONE = 0
SYS_SLEEP = 1
SYS_REBOOT = 2
SYS_CFG_MODE = 3
SYS_CLEAR_BOND = 4
SYS_LED_FLASH = 5
SYS_BATT_BLINK = 6
SYS_TOGGLE_LAYER = 7

# Pin modes
MODE_HI_Z = 0
MODE_BTN_ACTIVE_LOW = 1
MODE_BTN_ACTIVE_HIGH = 2
MODE_LED_STATUS = 3
MODE_LED_CHARGE = 4
MODE_QDEC_A = 5
MODE_QDEC_B = 6
MODE_OUT_LOW = 7
MODE_OUT_HIGH = 8
MODE_PWM_OUT = 9
MODE_ADC_IN = 10

PULL_NONE = 0
PULL_UP = 1
PULL_DOWN = 2

PFLAG_HIGH_DRIVE = 1 << 0
PFLAG_WAKE_EN = 1 << 1
PFLAG_INVERT = 1 << 2

CFLAG_ENABLE = 1 << 0
CFLAG_SWALLOW_SINGLE = 1 << 1
CFLAG_REQUIRE_ARMED = 1 << 2
CFLAG_REPEAT = 1 << 3
CFLAG_MOD_TAP = 1 << 4

GFLAG_USB_PROTECT = 1 << 3
GFLAG_NO_INSTANT_KEY = 1 << 5
GFLAG_NO_FAST_CLICK = 1 << 6
GFLAG_USB_HID_DISABLE = 1 << 7

DEFAULT_TUNING = {
    "debounce_ms": 10,
    "multiclick_ms": 200,
    "long_press_ms": 750,
    "hold_repeat_ms": 150,
}
GFLAG_LAYER_LEDS = 1 << 4

MIN_OTA_MV = 3500
BIND_HOST = "127.0.0.1"

APP_DIR = os.path.dirname(os.path.abspath(__file__))
UI_DIR = os.path.join(APP_DIR, "ui")
PROFILES_DIR = os.path.join(APP_DIR, "profiles")
DEFAULT_OTA_CANDIDATE = os.path.normpath(
    os.path.join(APP_DIR, "..", "build", "out", "yiser_j6_cfw_ota.bin")
)

os.makedirs(PROFILES_DIR, exist_ok=True)


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def pack_cfg_bytes(cfg: dict[str, Any]) -> tuple[bytes, int]:
    body = struct.pack(
        CFG_FMT[:-1],
        CFG_MAGIC,
        int(cfg.get("version", 1)) & 0xFF,
        *[int(x) & 0xFF for x in cfg["short_key"][:6]],
        *[int(x) & 0xFF for x in cfg["short_mod"][:6]],
        *[int(x) & 0xFF for x in cfg["long_key"][:6]],
        *[int(x) & 0xFF for x in cfg["long_mod"][:6]],
        int(cfg["idle_sleep_sec"]) & 0xFFFF,
        int(cfg["disconn_sleep_sec"]) & 0xFFFF,
        1 if cfg.get("wake_and_send") else 0,
        max(0, min(10, int(cfg.get("tx_power", 5)))),
        int(cfg.get("flags", 0)) & 0xFF,
        int(cfg.get("reserved", 0)) & 0xFF,
    )
    crc = crc16_ccitt(body)
    return body + struct.pack("<H", crc), crc


def _act_none() -> dict[str, int]:
    return {"type": ACT_NONE, "mod": 0, "code": 0}


def _act_key(code: int, mod: int = 0) -> dict[str, int]:
    return {"type": ACT_KEY, "mod": mod & 0xFF, "code": code & 0xFF}


def _act_cons(usage: int) -> dict[str, int]:
    return {"type": ACT_CONSUMER, "mod": (usage >> 8) & 0xFF, "code": usage & 0xFF}


def _act_sys(sys_code: int) -> dict[str, int]:
    return {"type": ACT_SYS, "mod": 0, "code": sys_code & 0xFF}


def _empty_key_entry() -> dict[str, dict[str, int]]:
    return {
        "short": _act_none(),
        "long": _act_none(),
        "double": _act_none(),
        "triple": _act_none(),
    }


def default_cfg_v2() -> dict[str, Any]:
    """Exact match to j6_cfg_set_defaults() in KandleClack v2.0 j6_cfw.c."""
    pins = []
    for _ in range(J6_KEY_COUNT):
        pins.append({"mode": MODE_BTN_ACTIVE_LOW, "pull": PULL_UP, "flags": PFLAG_WAKE_EN})
    pins.append({"mode": MODE_LED_STATUS, "pull": PULL_NONE, "flags": PFLAG_HIGH_DRIVE})  # 7: PB5 Blue
    pins.append({"mode": MODE_LED_CHARGE, "pull": PULL_NONE, "flags": PFLAG_HIGH_DRIVE})  # 8: PB6 Red
    pins.append({"mode": MODE_HI_Z, "pull": PULL_NONE, "flags": 0})  # 9: DM
    pins.append({"mode": MODE_HI_Z, "pull": PULL_NONE, "flags": 0})  # 10: DP
    pins.append({"mode": MODE_HI_Z, "pull": PULL_NONE, "flags": 0})  # 11: PB4

    keys = [[_empty_key_entry() for _ in range(J6_KEY_COUNT)] for _ in range(J6_LAYER_COUNT)]
    # Layer 0: Kindle defaults (USB-C UP verified on hardware)
    keys[0][0]["short"] = _act_key(0x51)  # K0: Down
    keys[0][1]["short"] = _act_key(0x52)  # K1: Up
    keys[0][2]["short"] = _act_key(0x4F)  # K2: Right
    keys[0][3]["short"] = _act_key(0x50)  # K3: Left
    keys[0][4]["short"] = _act_key(0x28)  # K4: Center / Enter
    keys[0][5]["triple"] = _act_sys(SYS_CFG_MODE)  # K5: Power / Btn 1
    keys[0][6]["short"] = _act_key(0x2C)  # K6: Btn 2 / Space
    keys[0][6]["triple"] = _act_sys(SYS_CFG_MODE)  # K6: 3x fallback (wired PA9 case)
    # Layer 1: Consumer media defaults
    keys[1][0]["short"] = _act_cons(0x00EA)  # K0: Vol Down
    keys[1][1]["short"] = _act_cons(0x00E9)  # K1: Vol Up
    keys[1][2]["short"] = _act_key(0x3A)  # K2: F1
    keys[1][3]["short"] = _act_key(0x3B)  # K3: F2
    keys[1][4]["short"] = _act_cons(0x00CD)  # K4: Play/Pause
    keys[1][5]["triple"] = _act_sys(SYS_CFG_MODE)  # K5: Power
    keys[1][6]["short"] = _act_cons(0x00E2)  # K6: Mute
    keys[1][6]["triple"] = _act_sys(SYS_CFG_MODE)

    combos = [
        {
            "pin_mask": 0x000C,  # K2 (Right/PA8) + K3 (Left/PA0)
            "hold_ms": 1500,
            "flags": CFLAG_ENABLE | CFLAG_SWALLOW_SINGLE | CFLAG_REQUIRE_ARMED,
            "act": _act_sys(SYS_SLEEP),
        },
        {
            "pin_mask": 0x0020,  # K5 (PA2) Power / Btn 1
            "hold_ms": 1500,
            "flags": CFLAG_ENABLE | CFLAG_SWALLOW_SINGLE | CFLAG_REQUIRE_ARMED,
            "act": _act_sys(SYS_SLEEP),
        },
        {
            "pin_mask": 0x0203,  # Hold K3 (Left/PA0) + Tap K2 (Right/PA8) -> F1
            "hold_ms": 250,
            "flags": CFLAG_ENABLE | CFLAG_SWALLOW_SINGLE | CFLAG_MOD_TAP,
            "act": _act_key(0x3A),
        },
        {
            "pin_mask": 0x0302,  # Hold K2 (Right/PA8) + Tap K3 (Left/PA0) -> F2
            "hold_ms": 250,
            "flags": CFLAG_ENABLE | CFLAG_SWALLOW_SINGLE | CFLAG_MOD_TAP,
            "act": _act_key(0x3B),
        },
    ]
    for _ in range(J6_MAX_COMBOS - 4):
        combos.append({"pin_mask": 0, "hold_ms": 0, "flags": 0, "act": _act_none()})

    qdec = {
        "enable": 0,
        "pin_a": 4,
        "pin_b": 5,
        "steps_per_detent": 4,
        "invert_dir": 0,
        "cw_act": _act_cons(0x00E9),
        "ccw_act": _act_cons(0x00EA),
    }
    pwr = {
        "idle_sleep_sec": 900,
        "disconn_sleep_sec": 120,
        "cfg_mode_timeout_sec": 180,
        "low_bat_mv": 3500,
        "led_search_ms": 2000,
        "led_cfg_ms": 2500,
        "combo_poll_ms": 50,
        "wake_and_send": 1,
        "tx_power": 3,
        "led_flags": 0xFF,
        "global_flags": GFLAG_USB_PROTECT,
    }
    return {
        "magic": CFG_V2_MAGIC,
        "version": CFG_V2_VERSION,
        "pins": pins,
        "keys": keys,
        "combos": combos,
        "qdec": qdec,
        "pwr": pwr,
    }


def _pack_act(a: dict[str, Any] | None) -> bytes:
    a = a or {}
    return struct.pack(
        "<BBB",
        int(a.get("type", 0)) & 0xFF,
        int(a.get("mod", 0)) & 0xFF,
        int(a.get("code", 0)) & 0xFF,
    )


def pack_cfg_v2_bytes(cfg: dict[str, Any]) -> tuple[bytes, int]:
    """Pack a v2 config dict into the exact 303-byte little-endian j6_cfg_v2_t wire format."""
    if not isinstance(cfg, dict) or not cfg.get("pins") or not cfg.get("keys") or not cfg.get("pwr"):
        raise ValueError("Refusing to pack empty v2 config (missing pins/keys/pwr).")
    parts = [struct.pack("<IB", CFG_V2_MAGIC, int(cfg.get("version", CFG_V2_VERSION)) & 0xFF)]
    pins = cfg.get("pins", [])
    for i in range(J6_PIN_COUNT):
        p = pins[i] if i < len(pins) else {}
        parts.append(struct.pack(
            "<BBB",
            int(p.get("mode", 0)) & 0xFF,
            int(p.get("pull", 0)) & 0xFF,
            int(p.get("flags", 0)) & 0xFF,
        ))
    keys = cfg.get("keys", [])
    for l in range(J6_LAYER_COUNT):
        layer = keys[l] if l < len(keys) else []
        for k in range(J6_KEY_COUNT):
            ke = layer[k] if k < len(layer) else {}
            for slot in ("short", "long", "double", "triple"):
                parts.append(_pack_act(ke.get(slot)))
    combos = cfg.get("combos", [])
    for i in range(J6_MAX_COMBOS):
        c = combos[i] if i < len(combos) else {}
        parts.append(struct.pack(
            "<HHB",
            int(c.get("pin_mask", 0)) & 0xFFFF,
            int(c.get("hold_ms", 0)) & 0xFFFF,
            int(c.get("flags", 0)) & 0xFF,
        ))
        parts.append(_pack_act(c.get("act")))
    q = cfg.get("qdec", {})
    parts.append(struct.pack(
        "<BBBBB",
        1 if q.get("enable") else 0,
        max(0, min(J6_PIN_COUNT - 1, int(q.get("pin_a", 4)))),
        max(0, min(J6_PIN_COUNT - 1, int(q.get("pin_b", 5)))),
        max(1, min(16, int(q.get("steps_per_detent", 4)))),
        1 if q.get("invert_dir") else 0,
    ))
    parts.append(_pack_act(q.get("cw_act")))
    parts.append(_pack_act(q.get("ccw_act")))
    pw = cfg.get("pwr", {})
    parts.append(struct.pack(
        "<HHHHHHBBBBB",
        int(pw.get("idle_sleep_sec", 900)) & 0xFFFF,
        int(pw.get("disconn_sleep_sec", 120)) & 0xFFFF,
        int(pw.get("cfg_mode_timeout_sec", 180)) & 0xFFFF,
        int(pw.get("low_bat_mv", 3500)) & 0xFFFF,
        int(pw.get("led_search_ms", 2000)) & 0xFFFF,
        int(pw.get("led_cfg_ms", 2500)) & 0xFFFF,
        max(20, min(200, int(pw.get("combo_poll_ms", 50)))),
        1 if pw.get("wake_and_send", 1) else 0,
        max(0, min(10, int(pw.get("tx_power", 3)))),
        int(pw.get("led_flags", 0xFF)) & 0xFF,
        int(pw.get("global_flags", GFLAG_USB_PROTECT)) & 0xFF,
    ))
    body = b"".join(parts)
    if len(body) != CFG_V2_SIZE - 2:
        raise ValueError(f"Internal v2 struct packing error: got {len(body)} B body, expected {CFG_V2_SIZE - 2}")
    crc = crc16_ccitt(body)
    return body + struct.pack("<H", crc), crc


def unpack_cfg_v2_bytes(raw: bytes) -> dict[str, Any]:
    """Unpack and CRC-verify a 303-byte j6_cfg_v2_t payload."""
    if len(raw) != CFG_V2_SIZE:
        raise ValueError(f"Bad v2 config size: got {len(raw)}, expected {CFG_V2_SIZE}")
    calc = crc16_ccitt(raw[:-2])
    (got_crc,) = struct.unpack_from("<H", raw, CFG_V2_SIZE - 2)
    if calc != got_crc:
        raise ValueError(f"v2 config CRC16 mismatch: calc 0x{calc:04X} != got 0x{got_crc:04X}")
    off = 0
    magic, version = struct.unpack_from("<IB", raw, off)
    off += 5
    if magic != CFG_V2_MAGIC or version != CFG_V2_VERSION:
        raise ValueError(f"Bad v2 magic/version: 0x{magic:08X} / v{version}")

    pins = []
    for _ in range(J6_PIN_COUNT):
        mode, pull, flags = struct.unpack_from("<BBB", raw, off)
        off += 3
        pins.append({"mode": mode, "pull": pull, "flags": flags})

    keys = []
    for _ in range(J6_LAYER_COUNT):
        layer = []
        for _ in range(J6_KEY_COUNT):
            ke = {}
            for slot in ("short", "long", "double", "triple"):
                t, m, c = struct.unpack_from("<BBB", raw, off)
                off += 3
                ke[slot] = {"type": t, "mod": m, "code": c}
            layer.append(ke)
        keys.append(layer)

    combos = []
    for _ in range(J6_MAX_COMBOS):
        pin_mask, hold_ms, flags, t, m, c = struct.unpack_from("<HHBBBB", raw, off)
        off += 8
        combos.append({
            "pin_mask": pin_mask,
            "hold_ms": hold_ms,
            "flags": flags,
            "act": {"type": t, "mod": m, "code": c},
        })

    en, pa, pb, spd, inv, cwt, cwm, cwc, ccwt, ccwm, ccwc = struct.unpack_from("<BBBBBBBBBBB", raw, off)
    off += 11
    qdec = {
        "enable": en,
        "pin_a": pa,
        "pin_b": pb,
        "steps_per_detent": spd,
        "invert_dir": inv,
        "cw_act": {"type": cwt, "mod": cwm, "code": cwc},
        "ccw_act": {"type": ccwt, "mod": ccwm, "code": ccwc},
    }

    (
        idle_s, disc_s, cfg_s, low_mv, led_search, led_cfg,
        combo_poll, wake_send, tx_pwr, led_flags, global_flags,
    ) = struct.unpack_from("<HHHHHHBBBBB", raw, off)
    off += 17
    pwr = {
        "idle_sleep_sec": idle_s,
        "disconn_sleep_sec": disc_s,
        "cfg_mode_timeout_sec": cfg_s,
        "low_bat_mv": low_mv,
        "led_search_ms": led_search,
        "led_cfg_ms": led_cfg,
        "combo_poll_ms": combo_poll,
        "wake_and_send": wake_send,
        "tx_power": tx_pwr,
        "led_flags": led_flags,
        "global_flags": global_flags,
    }
    return {
        "magic": magic,
        "version": version,
        "pins": pins,
        "keys": keys,
        "combos": combos,
        "qdec": qdec,
        "pwr": pwr,
        "crc16": got_crc,
        "raw_hex": raw.hex(" ").upper(),
    }


def file_info(path: str) -> dict[str, Any]:
    if not path or not os.path.isfile(path):
        return {"exists": False, "path": path or "", "name": "", "size": 0, "crc32": 0}
    with open(path, "rb") as f:
        data = f.read()
    return {
        "exists": True,
        "path": path,
        "name": os.path.basename(path),
        "size": len(data),
        "crc32": zlib.crc32(data) & 0xFFFFFFFF,
    }


def sanitize_profile_name(name: str) -> str:
    clean = re.sub(r"[^A-Za-z0-9_\-. ]+", "_", name.strip()).strip(" .")
    return clean[:64] or "profile"


# ---------------------------------------------------------------------------
# Native Windows USB Vendor HID Transport (zero extra dependencies)
# ---------------------------------------------------------------------------
USB_VID = 0x4C4A
USB_PID = 0x4155
USB_USAGE_PAGE = 0xFF02
USB_USAGE = 0x0002

if os.name == "nt":
    _setupapi = ctypes.windll.setupapi
    _hid = ctypes.windll.hid
    _kernel32 = ctypes.windll.kernel32

    class _GUID(ctypes.Structure):
        _fields_ = [
            ("Data1", wintypes.DWORD),
            ("Data2", wintypes.WORD),
            ("Data3", wintypes.WORD),
            ("Data4", ctypes.c_ubyte * 8),
        ]

    class _SP_DEVICE_INTERFACE_DATA(ctypes.Structure):
        _fields_ = [
            ("cbSize", wintypes.DWORD),
            ("InterfaceClassGuid", _GUID),
            ("Flags", wintypes.DWORD),
            ("Reserved", ctypes.c_size_t),
        ]

    class _HIDD_ATTRIBUTES(ctypes.Structure):
        _fields_ = [
            ("Size", wintypes.ULONG),
            ("VendorID", wintypes.USHORT),
            ("ProductID", wintypes.USHORT),
            ("VersionNumber", wintypes.USHORT),
        ]

    class _HIDP_CAPS(ctypes.Structure):
        _fields_ = [
            ("Usage", wintypes.USHORT),
            ("UsagePage", wintypes.USHORT),
            ("InputReportByteLength", wintypes.USHORT),
            ("OutputReportByteLength", wintypes.USHORT),
            ("FeatureReportByteLength", wintypes.USHORT),
            ("Reserved", wintypes.USHORT * 17),
            ("NumberLinkCollectionNodes", wintypes.USHORT),
            ("NumberInputButtonCaps", wintypes.USHORT),
            ("NumberInputValueCaps", wintypes.USHORT),
            ("NumberInputDataIndices", wintypes.USHORT),
            ("NumberOutputButtonCaps", wintypes.USHORT),
            ("NumberOutputValueCaps", wintypes.USHORT),
            ("NumberOutputDataIndices", wintypes.USHORT),
            ("NumberFeatureButtonCaps", wintypes.USHORT),
            ("NumberFeatureValueCaps", wintypes.USHORT),
            ("NumberFeatureDataIndices", wintypes.USHORT),
        ]

    class _OVERLAPPED(ctypes.Structure):
        _fields_ = [
            ("Internal", ctypes.c_size_t),
            ("InternalHigh", ctypes.c_size_t),
            ("Offset", wintypes.DWORD),
            ("OffsetHigh", wintypes.DWORD),
            ("hEvent", wintypes.HANDLE),
        ]

    _GENERIC_READ = 0x80000000
    _GENERIC_WRITE = 0x40000000
    _FILE_SHARE_READ = 0x00000001
    _FILE_SHARE_WRITE = 0x00000002
    _OPEN_EXISTING = 3
    _FILE_FLAG_OVERLAPPED = 0x40000000
    _DIGCF_PRESENT = 0x00000002
    _DIGCF_DEVICEINTERFACE = 0x00000010
    _INVALID_HANDLE_VALUE = wintypes.HANDLE(-1).value
    _ERROR_IO_PENDING = 997
    _WAIT_OBJECT_0 = 0
    _WAIT_TIMEOUT = 0x00000102

    _setupapi.SetupDiGetClassDevsW.restype = wintypes.HANDLE
    _setupapi.SetupDiGetClassDevsW.argtypes = [ctypes.POINTER(_GUID), wintypes.LPCWSTR, wintypes.HWND, wintypes.DWORD]
    _setupapi.SetupDiEnumDeviceInterfaces.argtypes = [
        wintypes.HANDLE, ctypes.c_void_p, ctypes.POINTER(_GUID), wintypes.DWORD, ctypes.POINTER(_SP_DEVICE_INTERFACE_DATA)
    ]
    _setupapi.SetupDiGetDeviceInterfaceDetailW.argtypes = [
        wintypes.HANDLE, ctypes.POINTER(_SP_DEVICE_INTERFACE_DATA), ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p
    ]
    _setupapi.SetupDiDestroyDeviceInfoList.argtypes = [wintypes.HANDLE]
    _hid.HidD_GetHidGuid.argtypes = [ctypes.POINTER(_GUID)]
    _hid.HidD_GetAttributes.argtypes = [wintypes.HANDLE, ctypes.POINTER(_HIDD_ATTRIBUTES)]
    _hid.HidD_GetPreparsedData.argtypes = [wintypes.HANDLE, ctypes.POINTER(ctypes.c_void_p)]
    _hid.HidD_FreePreparsedData.argtypes = [ctypes.c_void_p]
    _hid.HidP_GetCaps.argtypes = [ctypes.c_void_p, ctypes.POINTER(_HIDP_CAPS)]
    _kernel32.CreateFileW.restype = wintypes.HANDLE
    _kernel32.CreateFileW.argtypes = [
        wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE
    ]
    _kernel32.CreateEventW.restype = wintypes.HANDLE
    _kernel32.CreateEventW.argtypes = [ctypes.c_void_p, wintypes.BOOL, wintypes.BOOL, wintypes.LPCWSTR]
    _kernel32.SetEvent.argtypes = [wintypes.HANDLE]
    _kernel32.ResetEvent.argtypes = [wintypes.HANDLE]
    _kernel32.CancelIo.argtypes = [wintypes.HANDLE]
    _kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    _kernel32.ReadFile.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(_OVERLAPPED)]
    _kernel32.WriteFile.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(_OVERLAPPED)]
    _kernel32.GetOverlappedResult.argtypes = [wintypes.HANDLE, ctypes.POINTER(_OVERLAPPED), ctypes.POINTER(wintypes.DWORD), wintypes.BOOL]
    _kernel32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    _kernel32.WaitForMultipleObjects.argtypes = [wintypes.DWORD, ctypes.POINTER(wintypes.HANDLE), wintypes.BOOL, wintypes.DWORD]


def scan_usb_kandleclacks() -> list[dict[str, Any]]:
    """Enumerate connected KandleClack USB Vendor HID interfaces on Windows."""
    if os.name != "nt":
        return []
    guid = _GUID()
    _hid.HidD_GetHidGuid(ctypes.byref(guid))
    hdev = _setupapi.SetupDiGetClassDevsW(ctypes.byref(guid), None, None, _DIGCF_PRESENT | _DIGCF_DEVICEINTERFACE)
    if hdev == _INVALID_HANDLE_VALUE:
        return []
    results: list[dict[str, Any]] = []
    try:
        idx = 0
        did = _SP_DEVICE_INTERFACE_DATA()
        did.cbSize = ctypes.sizeof(_SP_DEVICE_INTERFACE_DATA)
        while _setupapi.SetupDiEnumDeviceInterfaces(hdev, None, ctypes.byref(guid), idx, ctypes.byref(did)):
            idx += 1
            req_size = wintypes.DWORD(0)
            _setupapi.SetupDiGetDeviceInterfaceDetailW(hdev, ctypes.byref(did), None, 0, ctypes.byref(req_size), None)
            if req_size.value == 0:
                continue
            buf = ctypes.create_string_buffer(req_size.value)
            cb_size = 8 if ctypes.sizeof(ctypes.c_void_p) == 8 else 6
            struct.pack_into("<I", buf, 0, cb_size)
            if not _setupapi.SetupDiGetDeviceInterfaceDetailW(hdev, ctypes.byref(did), buf, req_size.value, None, None):
                continue
            path = ctypes.wstring_at(ctypes.addressof(buf) + 4)
            h = _kernel32.CreateFileW(path, 0, _FILE_SHARE_READ | _FILE_SHARE_WRITE, None, _OPEN_EXISTING, 0, None)
            if h == _INVALID_HANDLE_VALUE:
                continue
            try:
                attr = _HIDD_ATTRIBUTES()
                attr.Size = ctypes.sizeof(_HIDD_ATTRIBUTES)
                if not _hid.HidD_GetAttributes(h, ctypes.byref(attr)):
                    continue
                if attr.VendorID != USB_VID or attr.ProductID != USB_PID:
                    continue
                pp = ctypes.c_void_p()
                if not _hid.HidD_GetPreparsedData(h, ctypes.byref(pp)):
                    continue
                try:
                    caps = _HIDP_CAPS()
                    if _hid.HidP_GetCaps(pp, ctypes.byref(caps)) == 0x00110000:
                        if caps.UsagePage == USB_USAGE_PAGE and caps.Usage == USB_USAGE:
                            results.append({
                                "name": "KandleClack [USB]",
                                "address": f"usb:{len(results)}",
                                "usb_path": path,
                                "rssi": 0,
                                "transport": "usb",
                            })
                finally:
                    _hid.HidD_FreePreparsedData(pp)
            finally:
                _kernel32.CloseHandle(h)
    finally:
        _setupapi.SetupDiDestroyDeviceInfoList(hdev)
    return results


class WinHidLink:
    """Async BleakClient-compatible wrapper over a Windows overlapped HID handle."""

    is_usb = True

    def __init__(self, device_path: str, disconnected_callback=None):
        self.device_path = device_path
        self._disconnected_cb = disconnected_callback
        self._handle = None
        self._stop_ev = None
        self._write_ev = None
        self._rx_thread: threading.Thread | None = None
        self._notify_cb = None
        self._loop: asyncio.AbstractEventLoop | None = None
        self._closed = True
        self._write_lock = threading.Lock()

    @property
    def is_connected(self) -> bool:
        return not self._closed and self._handle is not None

    async def connect(self):
        if os.name != "nt":
            raise RuntimeError("USB HID transport is only implemented on Windows.")
        self._loop = asyncio.get_running_loop()
        h = _kernel32.CreateFileW(
            self.device_path,
            _GENERIC_READ | _GENERIC_WRITE,
            _FILE_SHARE_READ | _FILE_SHARE_WRITE,
            None,
            _OPEN_EXISTING,
            _FILE_FLAG_OVERLAPPED,
            None,
        )
        if h == _INVALID_HANDLE_VALUE:
            err = ctypes.GetLastError()
            raise RuntimeError(f"Failed to open USB HID device (WinError {err}).")
        self._handle = h
        self._stop_ev = _kernel32.CreateEventW(None, True, False, None)
        self._write_ev = _kernel32.CreateEventW(None, True, False, None)
        self._closed = False

    async def start_notify(self, _uuid: str, cb):
        self._notify_cb = cb
        if self._rx_thread is None:
            self._rx_thread = threading.Thread(target=self._rx_loop, daemon=True)
            self._rx_thread.start()

    def _rx_loop(self):
        read_ev = _kernel32.CreateEventW(None, True, False, None)
        buf = (ctypes.c_ubyte * 65)()
        ov = _OVERLAPPED()
        ov.hEvent = read_ev
        handles = (wintypes.HANDLE * 2)(self._stop_ev, read_ev)
        unexpected_err = False
        try:
            while not self._closed:
                _kernel32.ResetEvent(read_ev)
                got = wintypes.DWORD(0)
                ok = _kernel32.ReadFile(self._handle, buf, 65, ctypes.byref(got), ctypes.byref(ov))
                if not ok:
                    err = ctypes.GetLastError()
                    if err != _ERROR_IO_PENDING:
                        unexpected_err = not self._closed
                        break
                    w = _kernel32.WaitForMultipleObjects(2, handles, False, 0xFFFFFFFF)
                    if w == _WAIT_OBJECT_0:
                        _kernel32.CancelIo(self._handle)
                        break
                    if w != _WAIT_OBJECT_0 + 1:
                        unexpected_err = not self._closed
                        break
                    if not _kernel32.GetOverlappedResult(self._handle, ctypes.byref(ov), ctypes.byref(got), False):
                        unexpected_err = not self._closed
                        break
                if got.value >= 4:
                    flen = int(buf[1])
                    if 2 <= flen <= 63 and (2 + flen) <= got.value:
                        frame = bytearray(bytes(buf[2 : 2 + flen]))
                        if self._notify_cb and self._loop and not self._loop.is_closed():
                            self._loop.call_soon_threadsafe(self._notify_cb, None, frame)
        finally:
            _kernel32.CloseHandle(read_ev)
            if unexpected_err and not self._closed:
                self._closed = True
                self._cleanup_handles()
                if self._disconnected_cb and self._loop and not self._loop.is_closed():
                    self._loop.call_soon_threadsafe(self._disconnected_cb, self)

    def _write_sync(self, data: bytes):
        if self._closed or self._handle is None:
            raise RuntimeError("USB HID disconnected.")
        if len(data) > 63:
            raise ValueError(f"USB HID frame too large ({len(data)} > 63 bytes).")
        pkt = bytearray(65)
        pkt[0] = 0x00  # Windows report ID byte for no-report-ID descriptor
        pkt[1] = len(data)
        pkt[2 : 2 + len(data)] = data
        raw = (ctypes.c_ubyte * 65).from_buffer(pkt)
        with self._write_lock:
            _kernel32.ResetEvent(self._write_ev)
            ov = _OVERLAPPED()
            ov.hEvent = self._write_ev
            written = wintypes.DWORD(0)
            ok = _kernel32.WriteFile(self._handle, raw, 65, ctypes.byref(written), ctypes.byref(ov))
            if not ok:
                err = ctypes.GetLastError()
                if err != _ERROR_IO_PENDING:
                    raise RuntimeError(f"USB HID write failed (WinError {err}).")
                w = _kernel32.WaitForSingleObject(self._write_ev, 2000)
                if w == _WAIT_TIMEOUT:
                    _kernel32.CancelIo(self._handle)
                    raise TimeoutError("USB HID write timed out.")
                if not _kernel32.GetOverlappedResult(self._handle, ctypes.byref(ov), ctypes.byref(written), False):
                    raise RuntimeError(f"USB HID write completion failed (WinError {ctypes.GetLastError()}).")

    async def write_gatt_char(self, _uuid: str, data: bytes, response: bool = False):
        await asyncio.to_thread(self._write_sync, bytes(data))

    def _cleanup_handles(self):
        if self._handle is not None:
            _kernel32.CloseHandle(self._handle)
            self._handle = None
        if self._stop_ev is not None:
            _kernel32.CloseHandle(self._stop_ev)
            self._stop_ev = None
        if self._write_ev is not None:
            _kernel32.CloseHandle(self._write_ev)
            self._write_ev = None

    async def disconnect(self):
        self._closed = True
        if self._stop_ev is not None:
            _kernel32.SetEvent(self._stop_ev)
        if self._rx_thread is not None and self._rx_thread.is_alive():
            self._rx_thread.join(timeout=0.5)
        self._rx_thread = None
        self._cleanup_handles()


# ---------------------------------------------------------------------------
# BLE Protocol Client
# ---------------------------------------------------------------------------
class J6Client:
    def __init__(self, client: BleakClient):
        self.client = client
        self.seq = 0
        self.pending: dict[tuple[int, int], asyncio.Future] = {}

    def _on_notify(self, _sender, data: bytearray):
        if len(data) < 3:
            return
        cmd = data[0] & 0x7F
        seq = data[1]
        status = data[2]
        payload = bytes(data[3:])
        fut = self.pending.get((cmd, seq))
        if fut and not fut.done():
            fut.set_result((status, payload))

    async def start(self):
        await self.client.start_notify(AE42_UUID, self._on_notify)

    async def request(self, cmd: int, payload: bytes = b"", timeout: float = 5.0, seq_override=None):
        if seq_override is None:
            self.seq = (self.seq + 1) & 0x7F
            seq = self.seq
        else:
            seq = seq_override
        fut = asyncio.get_running_loop().create_future()
        self.pending[(cmd, seq)] = fut
        try:
            await self.client.write_gatt_char(AE41_UUID, bytes([cmd, seq]) + payload, response=False)
            return await asyncio.wait_for(fut, timeout=timeout)
        finally:
            self.pending.pop((cmd, seq), None)

    async def get_info(self) -> dict[str, Any]:
        st, pl = await self.request(CMD_GET_INFO)
        if st != 0 or len(pl) < 14:
            raise RuntimeError(f"GET_INFO failed: {STATUS_NAMES.get(st, st)}")
        maj, min_, pat, vbat_mv, vbat_pct, wake_key, cfg_mode, ota_max, ota_act, ota_ver = struct.unpack(
            "<BBBHBBBIBB", pl[:14]
        )
        return {
            "version": f"{maj}.{min_}.{pat}",
            "vbat_mv": vbat_mv,
            "vbat_pct": vbat_pct,
            "wake_key": wake_key,
            "cfg_mode": bool(cfg_mode),
            "ota_max": ota_max,
            "ota_active": bool(ota_act),
            "ota_verified": bool(ota_ver),
        }

    async def get_cfg(self) -> dict[str, Any]:
        st, pl = await self.request(CMD_GET_CFG)
        if st != 0 or len(pl) != struct.calcsize(CFG_FMT):
            raise RuntimeError(f"GET_CFG failed: {STATUS_NAMES.get(st, st)} (len={len(pl)})")
        vals = struct.unpack(CFG_FMT, pl)
        return {
            "magic": vals[0],
            "version": vals[1],
            "short_key": list(vals[2:8]),
            "short_mod": list(vals[8:14]),
            "long_key": list(vals[14:20]),
            "long_mod": list(vals[20:26]),
            "idle_sleep_sec": vals[26],
            "disconn_sleep_sec": vals[27],
            "wake_and_send": vals[28],
            "tx_power": vals[29],
            "flags": vals[30],
            "reserved": vals[31],
            "crc16": vals[32],
            "raw_hex": pl.hex(" ").upper(),
        }

    async def set_cfg(self, cfg: dict[str, Any]):
        full, _crc = pack_cfg_bytes(cfg)
        st, _ = await self.request(CMD_SET_CFG, full)
        if st != 0:
            raise RuntimeError(f"SET_CFG failed: {STATUS_NAMES.get(st, st)}")

    async def reset_cfg(self):
        st, _ = await self.request(CMD_RESET_CFG)
        if st != 0:
            raise RuntimeError(f"RESET_CFG failed: {STATUS_NAMES.get(st, st)}")

    async def ctrl(self, action: int):
        st, _ = await self.request(CMD_CTRL, bytes([action & 0xFF]))
        if st != 0:
            raise RuntimeError(f"CTRL({action}) failed: {STATUS_NAMES.get(st, st)}")

    async def get_caps(self) -> dict[str, Any] | None:
        st, pl = await self.request(CMD_GET_CAPS, timeout=3.0)
        if st != 0 or len(pl) < 10:
            return None
        caps, cfg_size, pins, keys, layers, combos = struct.unpack("<IHBBBB", pl[:10])
        return {
            "caps": caps,
            "cfg_size": cfg_size,
            "pins": pins,
            "keys": keys,
            "layers": layers,
            "combos": combos,
        }

    async def get_cfg_v2(self, cfg_size: int = CFG_V2_SIZE) -> dict[str, Any]:
        buf = bytearray()
        for off in range(0, cfg_size, CFG_V2_CHUNK):
            clen = min(CFG_V2_CHUNK, cfg_size - off)
            st, pl = await self.request(CMD_GET_CFG_V2, struct.pack("<HB", off, clen))
            if st != 0 or len(pl) < 2 + clen:
                raise RuntimeError(f"GET_CFG_V2 failed at {off}: {STATUS_NAMES.get(st, st)} (len={len(pl)})")
            (ro,) = struct.unpack_from("<H", pl, 0)
            if ro != off:
                raise RuntimeError(f"GET_CFG_V2 offset mismatch: sent {off}, got {ro}")
            buf.extend(pl[2 : 2 + clen])
        return unpack_cfg_v2_bytes(bytes(buf))

    async def set_cfg_v2(self, cfg: dict[str, Any]):
        full, _crc = pack_cfg_v2_bytes(cfg)
        for off in range(0, len(full), CFG_V2_CHUNK):
            chunk = full[off : off + CFG_V2_CHUNK]
            st, _ = await self.request(CMD_SET_CFG_V2, struct.pack("<H", off) + chunk)
            if st != 0:
                raise RuntimeError(f"SET_CFG_V2 failed at {off}: {STATUS_NAMES.get(st, st)}")
        st, _ = await self.request(CMD_COMMIT_CFG_V2, timeout=8.0)
        if st != 0:
            raise RuntimeError(f"COMMIT_CFG_V2 failed: {STATUS_NAMES.get(st, st)}")

    async def reset_cfg_v2(self):
        st, _ = await self.request(CMD_RESET_CFG_V2, timeout=8.0)
        if st != 0:
            raise RuntimeError(f"RESET_CFG_V2 failed: {STATUS_NAMES.get(st, st)}")

    async def get_gpio_live(self) -> dict[str, Any]:
        st, pl = await self.request(CMD_GET_GPIO_LIVE)
        if st != 0 or len(pl) < 4:
            raise RuntimeError(f"GET_GPIO_LIVE failed: {STATUS_NAMES.get(st, st)}")
        pin_mask, active_layer, active_combos = struct.unpack("<HBB", pl[:4])
        return {
            "pin_mask": pin_mask,
            "active_layer": active_layer,
            "active_combos": active_combos,
        }

    async def set_gpio_out(self, pin_idx: int, level: int):
        st, _ = await self.request(CMD_SET_GPIO_OUT, bytes([pin_idx & 0xFF, 1 if level else 0]))
        if st != 0:
            raise RuntimeError(f"SET_GPIO_OUT failed: {STATUS_NAMES.get(st, st)}")

    async def get_name(self) -> str | None:
        st, pl = await self.request(CMD_GET_NAME, timeout=5.0)
        if st != 0:
            return None
        return pl.decode("ascii", errors="ignore").strip("\x00")

    async def set_name(self, name: str) -> str:
        clean = name.strip()
        if len(clean) > 24:
            raise ValueError("Name must be 24 characters or fewer.")
        raw = clean.encode("ascii")
        st, pl = await self.request(CMD_SET_NAME, raw, timeout=5.0)
        if st != 0:
            raise RuntimeError(f"SET_NAME failed: {STATUS_NAMES.get(st, st)}")
        return pl.decode("ascii", errors="ignore").strip("\x00")

    async def get_tuning(self) -> dict[str, int] | None:
        st, pl = await self.request(CMD_GET_TUNING, timeout=3.0)
        if st != 0 or len(pl) < 8:
            return None
        db, _rsv, mc, lp, hr = struct.unpack("<BBHHH", pl[:8])
        return {
            "debounce_ms": db,
            "multiclick_ms": mc,
            "long_press_ms": lp,
            "hold_repeat_ms": hr,
        }

    async def set_tuning(self, tuning: dict[str, int] | None) -> dict[str, int]:
        if tuning is None:
            payload = b""
        else:
            payload = struct.pack(
                "<BBHHH",
                max(5, min(60, int(tuning.get("debounce_ms", 10)))),
                0,
                max(100, min(600, int(tuning.get("multiclick_ms", 200)))),
                max(300, min(1200, int(tuning.get("long_press_ms", 750)))),
                max(50, min(1000, int(tuning.get("hold_repeat_ms", 150)))),
            )
        st, pl = await self.request(CMD_SET_TUNING, payload, timeout=5.0)
        if st != 0 or len(pl) < 8:
            raise RuntimeError(f"SET_TUNING failed: {STATUS_NAMES.get(st, st)}")
        db, _rsv, mc, lp, hr = struct.unpack("<BBHHH", pl[:8])
        return {
            "debounce_ms": db,
            "multiclick_ms": mc,
            "long_press_ms": lp,
            "hold_repeat_ms": hr,
        }

    async def ota_flash(self, path: str, progress_cb, log_cb):
        with open(path, "rb") as f:
            data = f.read()
        total = len(data)
        crc = zlib.crc32(data) & 0xFFFFFFFF
        log_cb(f"Starting OTA: {os.path.basename(path)} ({total:,} B, CRC32 0x{crc:08X})")

        st, _ = await self.request(CMD_OTA_BEGIN, b"J6OT" + struct.pack("<II", total, crc), timeout=10.0)
        if st != 0:
            raise RuntimeError(f"OTA_BEGIN failed: {STATUS_NAMES.get(st, st)}")

        chunk_size = 48
        off = 0
        seq = 0
        retries = 0
        while off < total:
            chunk_len = min(chunk_size, total - off, 256 - (off % 256))
            chunk = data[off : off + chunk_len]
            end_off = off + chunk_len
            want_ack = (end_off % 256 == 0) or (end_off == total)
            seq = (seq + 1) & 0x7F
            wire_seq = (seq | 0x80) if want_ack else seq

            if want_ack:
                try:
                    st, pl = await self.request(
                        CMD_OTA_DATA, struct.pack("<I", off) + chunk, timeout=10.0, seq_override=wire_seq
                    )
                    retries = 0
                except asyncio.TimeoutError:
                    retries += 1
                    if retries > 3:
                        raise RuntimeError(f"OTA_DATA timed out repeatedly at offset {off}")
                    log_cb(f"Timeout at offset {off}, retrying ({retries}/3)...")
                    continue
                if st != 0:
                    if len(pl) == 4:
                        remote_off = struct.unpack("<I", pl)[0]
                        log_cb(f"Syncing offset {off} -> {remote_off}")
                        off = remote_off
                        continue
                    raise RuntimeError(f"OTA_DATA failed at {off}: {STATUS_NAMES.get(st, st)}")
            else:
                await self.client.write_gatt_char(
                    AE41_UUID, bytes([CMD_OTA_DATA, wire_seq]) + struct.pack("<I", off) + chunk, response=False
                )
                await asyncio.sleep(0.003 if getattr(self.client, "is_usb", False) else 0.015)

            off = end_off
            progress_cb(off, total, "uploading")

        progress_cb(total, total, "verifying")
        log_cb("Upload finished. Verifying CRC32 on remote flash...")
        st, pl = await self.request(CMD_OTA_VERIFY, timeout=15.0)
        got_crc = struct.unpack("<I", pl)[0] if len(pl) == 4 else 0
        if st != 0:
            raise RuntimeError(f"OTA_VERIFY failed: {STATUS_NAMES.get(st, st)} (got 0x{got_crc:08X})")
        log_cb(f"CRC32 verified OK (0x{got_crc:08X}). Applying & rebooting...")

        progress_cb(total, total, "applying")
        st, _ = await self.request(CMD_OTA_APPLY, struct.pack("<I", 0xA55A1234), timeout=5.0)
        if st != 0:
            raise RuntimeError(f"OTA_APPLY failed: {STATUS_NAMES.get(st, st)}")
        progress_cb(total, total, "done")
        log_cb("OTA applied! Remote will reboot into the new firmware (~5 s).")


# ---------------------------------------------------------------------------
# App State & Background Asyncio Worker
# ---------------------------------------------------------------------------
class AppState:
    def __init__(self):
        self.lock = threading.Lock()
        self.loop = asyncio.new_event_loop()
        self.thread = threading.Thread(target=self._run_loop, daemon=True)
        self.bleak: BleakClient | None = None
        self.j6: J6Client | None = None

        self.connected = False
        self.scanning = False
        self.busy = False
        self.device_name = ""
        self.device_address = ""
        self.devices: list[dict[str, Any]] = []
        self.proto = 0
        self.caps: dict[str, Any] = {}
        self.gpio_live: dict[str, Any] = {}
        self.info: dict[str, Any] = {}
        self.cfg: dict[str, Any] = {}
        self.tuning: dict[str, int] = dict(DEFAULT_TUNING)
        self.last_error = ""
        self.logs: deque[str] = deque(maxlen=150)

        self.ota_file = file_info(DEFAULT_OTA_CANDIDATE if os.path.exists(DEFAULT_OTA_CANDIDATE) else "")
        self.ota_state = "idle"
        self.ota_done = 0
        self.ota_total = 0
        self.ota_error = ""

        self._usb_paths: dict[str, str] = {}
        self._temp_ota_path = ""
        self.log("Ready. Triple-click Side Power (PA9) on a Yiser-J6, then click Scan.")
        self.thread.start()

    def _run_loop(self):
        asyncio.set_event_loop(self.loop)
        self.loop.run_forever()

    def run_coro(self, coro, timeout: float = 60.0):
        return asyncio.run_coroutine_threadsafe(coro, self.loop).result(timeout=timeout)

    def log(self, msg: str):
        ts = datetime.now().strftime("%H:%M:%S")
        with self.lock:
            self.logs.append(f"[{ts}] {msg}")

    def _on_disconnect(self, _client):
        with self.lock:
            self.connected = False
            self.j6 = None
            self.bleak = None
            self.proto = 0
            self.caps = {}
            self.gpio_live = {}
        self.log("Device disconnected.")

    def list_profiles(self) -> list[str]:
        if not os.path.isdir(PROFILES_DIR):
            return []
        return sorted(f[:-5] for f in os.listdir(PROFILES_DIR) if f.lower().endswith(".json"))

    def snapshot(self) -> dict[str, Any]:
        with self.lock:
            return {
                "connected": self.connected,
                "scanning": self.scanning,
                "busy": self.busy,
                "device_name": self.device_name,
                "device_address": self.device_address,
                "devices": list(self.devices),
                "proto": self.proto,
                "caps": dict(self.caps),
                "gpio_live": dict(self.gpio_live),
                "info": dict(self.info),
                "cfg": dict(self.cfg),
                "tuning": dict(self.tuning),
                "default_cfg_v2": default_cfg_v2(),
                "last_error": self.last_error,
                "logs": list(self.logs),
                "ota": {
                    "file": dict(self.ota_file),
                    "state": self.ota_state,
                    "done": self.ota_done,
                    "total": self.ota_total,
                    "error": self.ota_error,
                    "min_mv": MIN_OTA_MV,
                },
                "profiles": self.list_profiles(),
            }

    async def scan(self, timeout: float = 6.0):
        with self.lock:
            self.scanning = True
            self.last_error = ""
        self.log(f"Scanning for USB & BLE Yiser-J6 / KandleClack boards ({timeout:.0f}s)...")
        try:
            usb_raw = scan_usb_kandleclacks()
            usb_paths = {d["address"]: d["usb_path"] for d in usb_raw}
            usb_found = [{k: v for k, v in d.items() if k != "usb_path"} for d in usb_raw]
            discovered = await BleakScanner.discover(timeout=timeout, return_adv=True)
            found = list(usb_found)
            for _addr, (dev, adv) in discovered.items():
                name = adv.local_name or dev.name or ""
                uuids = [u.lower() for u in (adv.service_uuids or [])]
                has_hid_or_j6 = any(("1812" in u or "ae30" in u) for u in uuids)
                if has_hid_or_j6 or any(k in name.lower() for k in ("yiser-j6", "kandleclack", "j6")):
                    found.append({
                        "name": name or "BLE HID Remote",
                        "address": dev.address,
                        "rssi": adv.rssi if adv.rssi is not None else -99,
                        "transport": "ble",
                    })
            ble_only = [d for d in found if d.get("transport") != "usb"]
            ble_only.sort(key=lambda x: x["rssi"], reverse=True)
            found = usb_found + ble_only
            with self.lock:
                self._usb_paths = usb_paths
                self.devices = found
            self.log(f"Scan complete: found {len(usb_found)} USB and {len(ble_only)} BLE board(s).")
            return found
        finally:
            with self.lock:
                self.scanning = False

    async def connect(self, address: str):
        if self.bleak and self.bleak.is_connected:
            await self.bleak.disconnect()
        with self.lock:
            self.busy = True
            self.last_error = ""
        self.log(f"Connecting to {address}...")
        try:
            if address.startswith("usb:"):
                with self.lock:
                    real_path = self._usb_paths.get(address)
                if not real_path:
                    usb_raw = scan_usb_kandleclacks()
                    with self.lock:
                        self._usb_paths = {d["address"]: d["usb_path"] for d in usb_raw}
                        real_path = self._usb_paths.get(address)
                if not real_path:
                    raise RuntimeError("USB device not found. Click Scan again.")
                client = WinHidLink(real_path, disconnected_callback=self._on_disconnect)
            else:
                client = BleakClient(address, disconnected_callback=self._on_disconnect)
            await client.connect()
            j6 = J6Client(client)
            await j6.start()
            info = await j6.get_info()
            caps = await j6.get_caps()
            if caps:
                proto = 2
                cfg = await j6.get_cfg_v2(caps.get("cfg_size", CFG_V2_SIZE))
                gpio_live = await j6.get_gpio_live()
                fw_name = await j6.get_name()
                fw_tuning = await j6.get_tuning()
            else:
                proto = 1
                caps = {}
                cfg = await j6.get_cfg()
                gpio_live = {}
                fw_name = None
                fw_tuning = None
            name = fw_name or ""
            if not name:
                for d in self.devices:
                    if d["address"].lower() == address.lower():
                        name = d["name"]
                        break
            with self.lock:
                self.bleak = client
                self.j6 = j6
                self.connected = True
                self.device_name = name or "KandleClack"
                self.device_address = address
                for d in self.devices:
                    if d["address"].lower() == address.lower():
                        d["name"] = self.device_name
                        break
                self.proto = proto
                self.caps = caps
                self.gpio_live = gpio_live
                self.info = info
                self.cfg = cfg
                self.tuning = fw_tuning or dict(DEFAULT_TUNING)
            ptag = "v2.0 platform" if proto == 2 else "v1.0.7 legacy"
            self.log(f"Connected to {self.device_name} ({address}) — FW v{info['version']} [{ptag}], {info['vbat_mv']/1000:.2f}V ({info['vbat_pct']}%)")
            return self.snapshot()
        except Exception as e:
            with self.lock:
                self.last_error = str(e)
            self.log(f"ERROR connecting: {e}")
            raise
        finally:
            with self.lock:
                self.busy = False

    async def disconnect(self):
        if self.bleak and self.bleak.is_connected:
            await self.bleak.disconnect()
        with self.lock:
            self.connected = False
            self.j6 = None
            self.bleak = None
            self.proto = 0
            self.caps = {}
            self.gpio_live = {}

    async def refresh(self):
        if not self.j6:
            raise RuntimeError("Not connected.")
        info = await self.j6.get_info()
        if self.proto == 2:
            cfg = await self.j6.get_cfg_v2(self.caps.get("cfg_size", CFG_V2_SIZE))
            gpio_live = await self.j6.get_gpio_live()
            fw_tuning = await self.j6.get_tuning()
        else:
            cfg = await self.j6.get_cfg()
            gpio_live = {}
            fw_tuning = None
        with self.lock:
            self.info = info
            self.cfg = cfg
            self.gpio_live = gpio_live
            if fw_tuning:
                self.tuning = fw_tuning
        self.log("Refreshed device status & config.")
        return self.snapshot()

    async def save_cfg(self, new_cfg: dict[str, Any]):
        if not self.j6:
            raise RuntimeError("Not connected.")
        with self.lock:
            self.busy = True
        try:
            if self.proto == 2:
                await self.j6.set_cfg_v2(new_cfg)
                info = await self.j6.get_info()
                cfg = await self.j6.get_cfg_v2(self.caps.get("cfg_size", CFG_V2_SIZE))
                gpio_live = await self.j6.get_gpio_live()
            else:
                await self.j6.set_cfg(new_cfg)
                info = await self.j6.get_info()
                cfg = await self.j6.get_cfg()
                gpio_live = {}
            with self.lock:
                self.info = info
                self.cfg = cfg
                self.gpio_live = gpio_live
            self.log("Saved config to VM flash & applied live.")
            return self.snapshot()
        finally:
            with self.lock:
                self.busy = False

    async def reset_cfg(self):
        if not self.j6:
            raise RuntimeError("Not connected.")
        with self.lock:
            self.busy = True
        try:
            if self.proto == 2:
                await self.j6.reset_cfg_v2()
                info = await self.j6.get_info()
                cfg = await self.j6.get_cfg_v2(self.caps.get("cfg_size", CFG_V2_SIZE))
                gpio_live = await self.j6.get_gpio_live()
            else:
                await self.j6.reset_cfg()
                info = await self.j6.get_info()
                cfg = await self.j6.get_cfg()
                gpio_live = {}
            with self.lock:
                self.info = info
                self.cfg = cfg
                self.gpio_live = gpio_live
            self.log("Restored factory default config.")
            return self.snapshot()
        finally:
            with self.lock:
                self.busy = False

    async def poll_gpio_live(self):
        if not self.j6:
            raise RuntimeError("Not connected.")
        if self.proto != 2:
            raise RuntimeError("Live GPIO requires KandleClack v2.0 firmware.")
        gl = await self.j6.get_gpio_live()
        with self.lock:
            self.gpio_live = gl
        return gl

    async def set_gpio_out(self, pin_idx: int, level: int):
        if not self.j6:
            raise RuntimeError("Not connected.")
        if self.proto != 2:
            raise RuntimeError("Live GPIO output requires KandleClack v2.0 firmware.")
        await self.j6.set_gpio_out(pin_idx, level)
        gl = await self.j6.get_gpio_live()
        with self.lock:
            self.gpio_live = gl
        self.log(f"Set pin {pin_idx} -> {'HIGH' if level else 'LOW'}.")
        return gl

    async def ctrl(self, action: int):
        if not self.j6:
            raise RuntimeError("Not connected.")
        await self.j6.ctrl(action)
        self.log(f"Sent CTRL command {action}.")

    async def set_device_name(self, name: str):
        if not self.j6:
            raise RuntimeError("Not connected.")
        if self.proto != 2:
            raise RuntimeError("Device rename requires KandleClack v2.0.6+ firmware.")
        new_name = await self.j6.set_name(name)
        with self.lock:
            self.device_name = new_name or "KandleClack"
            for d in self.devices:
                if d["address"].lower() == self.device_address.lower():
                    d["name"] = self.device_name
                    break
        self.log(f"Renamed device to '{self.device_name}' (saved to VM; re-pair OS if cached).")
        return self.snapshot()

    async def save_tuning(self, tuning: dict[str, int] | None):
        if not self.j6:
            raise RuntimeError("Not connected.")
        if self.proto != 2:
            raise RuntimeError("Input timing tuning requires KandleClack v2.2.3+ firmware.")
        applied = await self.j6.set_tuning(tuning)
        with self.lock:
            self.tuning = applied
        self.log(
            f"Saved input timing: debounce {applied['debounce_ms']} ms, "
            f"multi-click {applied['multiclick_ms']} ms, long {applied['long_press_ms']} ms, "
            f"repeat {applied['hold_repeat_ms']} ms."
        )
        return self.snapshot()

    def start_ota_thread(self):
        with self.lock:
            if not self.j6:
                raise RuntimeError("Not connected.")
            if not self.ota_file.get("exists"):
                raise RuntimeError("No firmware .bin file selected.")
            if self.info.get("vbat_mv", 0) < MIN_OTA_MV:
                raise RuntimeError("Battery is below 3.50 V — charge remote before flashing.")
            max_sz = self.info.get("ota_max", 0)
            if max_sz and self.ota_file["size"] > max_sz:
                raise RuntimeError(f"Firmware too large ({self.ota_file['size']:,} B > {max_sz:,} B).")
            path = self.ota_file["path"]
            self.ota_state = "starting"
            self.ota_done = 0
            self.ota_total = self.ota_file["size"]
            self.ota_error = ""
            self.busy = True

        def _cb(done, total, st):
            with self.lock:
                self.ota_done = done
                self.ota_total = total
                self.ota_state = st

        async def _run():
            try:
                await self.j6.ota_flash(path, _cb, self.log)
            except Exception as e:
                with self.lock:
                    self.ota_state = "error"
                    self.ota_error = str(e)
                self.log(f"OTA ERROR: {e}")
            finally:
                with self.lock:
                    self.busy = False

        asyncio.run_coroutine_threadsafe(_run(), self.loop)

    def shutdown(self):
        try:
            if self.bleak and self.bleak.is_connected:
                asyncio.run_coroutine_threadsafe(self.bleak.disconnect(), self.loop).result(timeout=2.0)
        except Exception:
            pass
        if self._temp_ota_path and os.path.exists(self._temp_ota_path):
            try:
                os.remove(self._temp_ota_path)
            except OSError:
                pass
        self.loop.call_soon_threadsafe(self.loop.stop)


STATE = AppState()


# ---------------------------------------------------------------------------
# Local HTTP Server
# ---------------------------------------------------------------------------
class StudioHandler(BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        return

    def _send_json(self, obj: Any, status: int = 200):
        raw = json.dumps(obj).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(raw)

    def _read_json(self) -> dict[str, Any]:
        length = int(self.headers.get("Content-Length", "0"))
        if not length:
            return {}
        return json.loads(self.rfile.read(length).decode("utf-8"))

    def do_GET(self):
        path = urlparse(self.path).path
        if path in ("/", "/index.html"):
            index = os.path.join(UI_DIR, "index.html")
            with open(index, "rb") as f:
                data = f.read()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(data)
            return

        if path == "/api/state":
            self._send_json(STATE.snapshot())
            return

        if path == "/api/profiles":
            self._send_json({"profiles": STATE.list_profiles()})
            return

        if path == "/api/ahk/status":
            self._send_json({"ok": True, **ahk_manager.get_status()})
            return

        if path == "/api/ahk/audio_devices":
            try:
                devs = ahk_manager.list_audio_playback_devices()
                self._send_json({"ok": True, "devices": devs})
            except Exception as e:
                self._send_json({"ok": False, "error": str(e), "devices": []}, status=400)
            return

        self.send_error(HTTPStatus.NOT_FOUND)

    def do_POST(self):
        path = urlparse(self.path).path
        try:
            if path == "/api/scan":
                body = self._read_json()
                devices = STATE.run_coro(STATE.scan(float(body.get("timeout", 6.0))), timeout=20.0)
                self._send_json({"ok": True, "devices": devices, "state": STATE.snapshot()})
                return

            if path == "/api/connect":
                body = self._read_json()
                addr = body.get("address", "")
                if not addr:
                    raise ValueError("Missing device address.")
                snap = STATE.run_coro(STATE.connect(addr), timeout=25.0)
                self._send_json({"ok": True, "state": snap})
                return

            if path == "/api/disconnect":
                STATE.run_coro(STATE.disconnect(), timeout=10.0)
                self._send_json({"ok": True, "state": STATE.snapshot()})
                return

            if path == "/api/refresh":
                snap = STATE.run_coro(STATE.refresh(), timeout=10.0)
                self._send_json({"ok": True, "state": snap})
                return

            if path == "/api/set_cfg":
                body = self._read_json()
                cfg_obj = body.get("cfg", body) if isinstance(body, dict) and "cfg" in body and "pins" not in body else body
                snap = STATE.run_coro(STATE.save_cfg(cfg_obj), timeout=10.0)
                self._send_json({"ok": True, "state": snap})
                return

            if path == "/api/reset_cfg":
                snap = STATE.run_coro(STATE.reset_cfg(), timeout=10.0)
                self._send_json({"ok": True, "state": snap})
                return

            if path == "/api/ctrl":
                body = self._read_json()
                STATE.run_coro(STATE.ctrl(int(body["action"])), timeout=10.0)
                self._send_json({"ok": True, "state": STATE.snapshot()})
                return

            if path == "/api/name":
                body = self._read_json()
                snap = STATE.run_coro(STATE.set_device_name(str(body.get("name", ""))), timeout=10.0)
                self._send_json({"ok": True, "state": snap})
                return

            if path == "/api/tuning":
                body = self._read_json()
                tuning = None if body.get("reset") else body
                snap = STATE.run_coro(STATE.save_tuning(tuning), timeout=10.0)
                self._send_json({"ok": True, "state": snap})
                return

            if path == "/api/gpio/live":
                gl = STATE.run_coro(STATE.poll_gpio_live(), timeout=10.0)
                self._send_json({"ok": True, "gpio_live": gl, "state": STATE.snapshot()})
                return

            if path == "/api/gpio/set":
                body = self._read_json()
                pin_idx = int(body["pin_idx"])
                level = 1 if body.get("level") else 0
                gl = STATE.run_coro(STATE.set_gpio_out(pin_idx, level), timeout=10.0)
                self._send_json({"ok": True, "gpio_live": gl, "state": STATE.snapshot()})
                return

            if path == "/api/ota/pick":
                import tkinter as tk
                from tkinter import filedialog
                root = tk.Tk()
                root.withdraw()
                root.attributes("-topmost", True)
                init_dir = os.path.dirname(STATE.ota_file["path"]) if STATE.ota_file.get("path") else APP_DIR
                chosen = filedialog.askopenfilename(
                    title="Select Yiser-J6 / KandleClack OTA Firmware (.bin)",
                    initialdir=init_dir if os.path.isdir(init_dir) else APP_DIR,
                    filetypes=[("OTA Binary", "*.bin"), ("All files", "*.*")],
                )
                root.destroy()
                if chosen:
                    with STATE.lock:
                        STATE.ota_file = file_info(chosen)
                        STATE.ota_state = "idle"
                    STATE.log(f"Selected OTA image: {os.path.basename(chosen)} ({STATE.ota_file['size']:,} B)")
                self._send_json({"ok": True, "state": STATE.snapshot()})
                return

            if path == "/api/ota/upload":
                length = int(self.headers.get("Content-Length", "0"))
                filename = self.headers.get("X-Filename", "firmware.bin")
                data = self.rfile.read(length)
                fd, tmp_path = tempfile.mkstemp(prefix="j6_ota_", suffix=".bin")
                with os.fdopen(fd, "wb") as f:
                    f.write(data)
                with STATE.lock:
                    if STATE._temp_ota_path and os.path.exists(STATE._temp_ota_path):
                        try:
                            os.remove(STATE._temp_ota_path)
                        except OSError:
                            pass
                    STATE._temp_ota_path = tmp_path
                    STATE.ota_file = {
                        "exists": True,
                        "path": tmp_path,
                        "name": filename,
                        "size": len(data),
                        "crc32": zlib.crc32(data) & 0xFFFFFFFF,
                    }
                    STATE.ota_state = "idle"
                STATE.log(f"Loaded OTA image: {filename} ({len(data):,} B, CRC32 0x{STATE.ota_file['crc32']:08X})")
                self._send_json({"ok": True, "state": STATE.snapshot()})
                return

            if path == "/api/ota/flash":
                STATE.start_ota_thread()
                self._send_json({"ok": True, "state": STATE.snapshot()})
                return

            if path == "/api/profiles/save":
                body = self._read_json()
                name = sanitize_profile_name(body.get("name", "profile"))
                p = os.path.join(PROFILES_DIR, f"{name}.json")
                with open(p, "w", encoding="utf-8") as f:
                    json.dump(body.get("data", {}), f, indent=2)
                STATE.log(f"Saved profile '{name}'.")
                self._send_json({"ok": True, "name": name, "state": STATE.snapshot()})
                return

            if path == "/api/profiles/load":
                body = self._read_json()
                name = sanitize_profile_name(body.get("name", ""))
                p = os.path.join(PROFILES_DIR, f"{name}.json")
                if not os.path.isfile(p):
                    raise FileNotFoundError(f"Profile '{name}' not found.")
                with open(p, "r", encoding="utf-8") as f:
                    data = json.load(f)
                STATE.log(f"Loaded profile '{name}'.")
                self._send_json({"ok": True, "name": name, "data": data})
                return

            if path == "/api/profiles/delete":
                body = self._read_json()
                name = sanitize_profile_name(body.get("name", ""))
                p = os.path.join(PROFILES_DIR, f"{name}.json")
                if os.path.isfile(p):
                    os.remove(p)
                STATE.log(f"Deleted profile '{name}'.")
                self._send_json({"ok": True, "state": STATE.snapshot()})
                return

            if path == "/api/ahk/save":
                body = self._read_json()
                macros = body.get("macros")
                if not isinstance(macros, list):
                    raise ValueError("Expected 'macros' list.")
                ahk_manager.save_macros(macros, write_script=True)
                reloaded = False
                if ahk_manager.get_running_pid():
                    ahk_manager.start_ahk()
                    reloaded = True
                STATE.log(f"Saved {len(macros)} AHK macro(s)" + (" and reloaded AutoHotkey." if reloaded else "."))
                self._send_json({"ok": True, "reloaded": reloaded, **ahk_manager.get_status()})
                return

            if path == "/api/ahk/start":
                info = ahk_manager.start_ahk()
                STATE.log(f"Started AutoHotkey v2 (PID {info['pid']}).")
                self._send_json({"ok": True, "started": info, **ahk_manager.get_status()})
                return

            if path == "/api/ahk/stop":
                info = ahk_manager.stop_ahk()
                STATE.log("Stopped AutoHotkey v2 macro script.")
                self._send_json({"ok": True, "stopped": info, **ahk_manager.get_status()})
                return

            if path == "/api/ahk/startup":
                body = self._read_json()
                enabled = ahk_manager.set_startup_enabled(bool(body.get("enable", False)))
                STATE.log(f"AutoHotkey Windows Startup {'enabled' if enabled else 'disabled'}.")
                self._send_json({"ok": True, **ahk_manager.get_status()})
                return

            if path == "/api/ahk/install":
                res = ahk_manager.install_ahk_v2()
                STATE.log(res.get("message", "AutoHotkey install step finished."))
                self._send_json({"ok": True, "install": res, **ahk_manager.get_status()})
                return

            if path == "/api/ahk/open_folder":
                os.makedirs(ahk_manager.MACROS_DIR, exist_ok=True)
                if hasattr(os, "startfile"):
                    os.startfile(ahk_manager.MACROS_DIR)
                self._send_json({"ok": True, "path": ahk_manager.MACROS_DIR})
                return

            if path == "/api/ahk/test_audio":
                body = self._read_json()
                ids = body.get("device_ids") if isinstance(body, dict) else None
                res = ahk_manager.cycle_audio_devices(ids)
                STATE.log(f"Audio output switched -> {res['switched_to']['name']}")
                self._send_json({"ok": True, **res, "devices": ahk_manager.list_audio_playback_devices()})
                return

            self.send_error(HTTPStatus.NOT_FOUND)
        except Exception as e:
            self._send_json({"ok": False, "error": str(e)}, status=400)


def launch_app_window(url: str):
    edge_paths = [
        r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
        r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
        shutil.which("msedge") or "",
        shutil.which("chrome") or "",
    ]
    for exe in edge_paths:
        if exe and os.path.isfile(exe):
            try:
                subprocess.Popen(
                    [exe, f"--app={url}", "--window-size=1260,860", "--disable-extensions"],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                )
                return
            except Exception:
                pass
    webbrowser.open(url)


def main():
    server = ThreadingHTTPServer((BIND_HOST, 0), StudioHandler)
    port = server.server_address[1]
    url = f"http://{BIND_HOST}:{port}"
    print(f"Yiser-J6 Studio running at {url}")
    print("Close this console window (or press Ctrl+C) to stop the app.")
    threading.Timer(0.25, lambda: launch_app_window(url)).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        STATE.shutdown()
        server.server_close()


if __name__ == "__main__":
    main()
