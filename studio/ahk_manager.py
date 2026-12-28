"""AutoHotkey v2 & Windows Core Audio manager for Yiser-J6 Studio.

Manages:
  - Macro definitions persisted in studio/macros/macros.json
  - Generated standalone AutoHotkey v2 script at studio/macros/yiser_j6_macros.ahk
  - Pure-ctypes Windows Core Audio playback device enumeration & switching
  - AutoHotkey v2 detection, detached launch/reload/stop, winget install, and
    Windows Startup folder toggle.

Zero extra pip packages required.
"""
from __future__ import annotations

import ctypes
from ctypes import wintypes
import json
import os
import shutil
import subprocess
import time
import uuid
import webbrowser
from typing import Any

APP_DIR = os.path.dirname(os.path.abspath(__file__))
MACROS_DIR = os.path.join(APP_DIR, "macros")
MACROS_JSON = os.path.join(MACROS_DIR, "macros.json")
AHK_SCRIPT_PATH = os.path.join(MACROS_DIR, "yiser_j6_macros.ahk")
PID_FILE = os.path.join(MACROS_DIR, "ahk.pid")

STARTUP_VBS = os.path.join(
    os.environ.get("APPDATA", ""),
    "Microsoft",
    "Windows",
    "Start Menu",
    "Programs",
    "Startup",
    "YiserJ6Macros.vbs",
)

os.makedirs(MACROS_DIR, exist_ok=True)

# ---------------------------------------------------------------------------
# HID Usage ID -> AHK v2 key name mapping (matches Yiser-J6 Studio HID_KEYS)
# ---------------------------------------------------------------------------
HID_TO_AHK: dict[int, str] = {
    0x04: "a", 0x05: "b", 0x06: "c", 0x07: "d", 0x08: "e", 0x09: "f",
    0x0A: "g", 0x0B: "h", 0x0C: "i", 0x0D: "j", 0x0E: "k", 0x0F: "l",
    0x10: "m", 0x11: "n", 0x12: "o", 0x13: "p", 0x14: "q", 0x15: "r",
    0x16: "s", 0x17: "t", 0x18: "u", 0x19: "v", 0x1A: "w", 0x1B: "x",
    0x1C: "y", 0x1D: "z",
    0x1E: "1", 0x1F: "2", 0x20: "3", 0x21: "4", 0x22: "5",
    0x23: "6", 0x24: "7", 0x25: "8", 0x26: "9", 0x27: "0",
    0x28: "Enter", 0x29: "Escape", 0x2A: "Backspace", 0x2B: "Tab", 0x2C: "Space",
    0x2D: "-", 0x2E: "=", 0x2F: "[", 0x30: "]", 0x31: "\\",
    0x33: ";", 0x34: "'", 0x35: "`", 0x36: ",", 0x37: ".", 0x38: "/",
    0x3A: "F1", 0x3B: "F2", 0x3C: "F3", 0x3D: "F4", 0x3E: "F5", 0x3F: "F6",
    0x40: "F7", 0x41: "F8", 0x42: "F9", 0x43: "F10", 0x44: "F11", 0x45: "F12",
    0x49: "Insert", 0x4A: "Home", 0x4B: "PgUp", 0x4C: "Delete", 0x4D: "End", 0x4E: "PgDn",
    0x4F: "Right", 0x50: "Left", 0x51: "Down", 0x52: "Up",
    0x68: "F13", 0x69: "F14", 0x6A: "F15", 0x6B: "F16", 0x6C: "F17", 0x6D: "F18",
    0x6E: "F19", 0x6F: "F20", 0x70: "F21", 0x71: "F22", 0x72: "F23", 0x73: "F24",
}

# ---------------------------------------------------------------------------
# Windows Core Audio COM helpers (pure ctypes)
# ---------------------------------------------------------------------------
class _GUID(ctypes.Structure):
    _fields_ = [
        ("Data1", wintypes.DWORD),
        ("Data2", wintypes.WORD),
        ("Data3", wintypes.WORD),
        ("Data4", ctypes.c_ubyte * 8),
    ]

    @classmethod
    def from_str(cls, s: str) -> "_GUID":
        u = uuid.UUID(s)
        g = cls()
        g.Data1, g.Data2, g.Data3 = u.time_low, u.time_mid, u.time_hi_version
        for i, b in enumerate(u.bytes[8:]):
            g.Data4[i] = b
        return g


class _PROPERTYKEY(ctypes.Structure):
    _fields_ = [
        ("fmtid", _GUID),
        ("pid", wintypes.DWORD),
    ]


class _PROPVARIANT(ctypes.Structure):
    _fields_ = [
        ("vt", wintypes.WORD),
        ("wReserved1", wintypes.WORD),
        ("wReserved2", wintypes.WORD),
        ("wReserved3", wintypes.WORD),
        ("pwszVal", ctypes.c_void_p),
        ("pad", ctypes.c_ulonglong),
    ]


CLSID_MMDeviceEnumerator = _GUID.from_str("{BCDE0395-E52F-467C-8E3D-C4579291692E}")
IID_IMMDeviceEnumerator = _GUID.from_str("{A95664D2-9614-4F35-A746-DE8DB63617E6}")
CLSID_PolicyConfigClient = _GUID.from_str("{870AF99C-171D-4F9E-AF0D-E63DF40C2BC9}")
IID_IPolicyConfig = _GUID.from_str("{F8679F50-850A-41CF-9C72-430F290290C8}")
PKEY_Device_FriendlyName = _PROPERTYKEY(
    _GUID.from_str("{A45C254E-DF1C-4EFD-8020-67D146A850E0}"), 14
)

COINIT_MULTITHREADED = 0x0
CLSCTX_ALL = 23
DEVICE_STATE_ACTIVE = 0x1
E_RENDER = 0
E_CONSOLE = 0
E_MULTIMEDIA = 1
E_COMMUNICATIONS = 2
STGM_READ = 0
VT_LPWSTR = 31

_ole32 = ctypes.OleDLL("ole32")
_ole32.CoInitializeEx.argtypes = [ctypes.c_void_p, wintypes.DWORD]
_ole32.CoInitializeEx.restype = ctypes.c_long
_ole32.CoCreateInstance.argtypes = [
    ctypes.POINTER(_GUID), ctypes.c_void_p, wintypes.DWORD,
    ctypes.POINTER(_GUID), ctypes.POINTER(ctypes.c_void_p),
]
_ole32.CoCreateInstance.restype = ctypes.c_long
_ole32.CoTaskMemFree.argtypes = [ctypes.c_void_p]
_ole32.CoTaskMemFree.restype = None
_ole32.PropVariantClear.argtypes = [ctypes.POINTER(_PROPVARIANT)]
_ole32.PropVariantClear.restype = ctypes.c_long


def _com_vtable(ptr: ctypes.c_void_p, index: int, restype: Any, *argtypes: Any):
    vtbl_ptr = ctypes.cast(ptr, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
    fn_type = ctypes.WINFUNCTYPE(restype, ctypes.c_void_p, *argtypes)
    return fn_type(vtbl_ptr[index])


def _com_release(ptr: ctypes.c_void_p | None) -> None:
    if ptr and ptr.value:
        release = _com_vtable(ptr, 2, wintypes.ULONG)
        release(ptr)


def _co_init() -> None:
    # S_OK (0), S_FALSE (1), or RPC_E_CHANGED_MODE (-2147417850) are all safe to proceed.
    try:
        _ole32.CoInitializeEx(None, COINIT_MULTITHREADED)
    except OSError:
        pass


def _get_device_id(p_dev: ctypes.c_void_p) -> str:
    get_id = _com_vtable(p_dev, 5, ctypes.c_long, ctypes.POINTER(ctypes.c_void_p))
    id_ptr = ctypes.c_void_p()
    hr = get_id(p_dev, ctypes.byref(id_ptr))
    if hr != 0 or not id_ptr.value:
        return ""
    try:
        return ctypes.wstring_at(id_ptr.value)
    finally:
        _ole32.CoTaskMemFree(id_ptr)


def _get_device_friendly_name(p_dev: ctypes.c_void_p) -> str:
    open_ps = _com_vtable(p_dev, 4, ctypes.c_long, wintypes.DWORD, ctypes.POINTER(ctypes.c_void_p))
    p_store = ctypes.c_void_p()
    if open_ps(p_dev, STGM_READ, ctypes.byref(p_store)) != 0 or not p_store.value:
        return ""
    try:
        get_val = _com_vtable(
            p_store, 5, ctypes.c_long, ctypes.POINTER(_PROPERTYKEY), ctypes.POINTER(_PROPVARIANT)
        )
        pv = _PROPVARIANT()
        if get_val(p_store, ctypes.byref(PKEY_Device_FriendlyName), ctypes.byref(pv)) != 0:
            return ""
        try:
            if pv.vt == VT_LPWSTR and pv.pwszVal:
                return ctypes.wstring_at(pv.pwszVal)
            return ""
        finally:
            _ole32.PropVariantClear(ctypes.byref(pv))
    finally:
        _com_release(p_store)


def list_audio_playback_devices() -> list[dict[str, Any]]:
    """Return active Windows audio playback devices with default flag."""
    if os.name != "nt":
        return []
    _co_init()
    p_enum = ctypes.c_void_p()
    hr = _ole32.CoCreateInstance(
        ctypes.byref(CLSID_MMDeviceEnumerator),
        None,
        CLSCTX_ALL,
        ctypes.byref(IID_IMMDeviceEnumerator),
        ctypes.byref(p_enum),
    )
    if hr != 0 or not p_enum.value:
        raise OSError(f"CoCreateInstance(MMDeviceEnumerator) failed: 0x{hr & 0xFFFFFFFF:08X}")

    devices: list[dict[str, Any]] = []
    try:
        default_id = ""
        get_default = _com_vtable(
            p_enum, 4, ctypes.c_long, ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_void_p)
        )
        p_def = ctypes.c_void_p()
        if get_default(p_enum, E_RENDER, E_CONSOLE, ctypes.byref(p_def)) == 0 and p_def.value:
            try:
                default_id = _get_device_id(p_def)
            finally:
                _com_release(p_def)

        enum_ep = _com_vtable(
            p_enum, 3, ctypes.c_long, ctypes.c_int, wintypes.DWORD, ctypes.POINTER(ctypes.c_void_p)
        )
        p_coll = ctypes.c_void_p()
        hr = enum_ep(p_enum, E_RENDER, DEVICE_STATE_ACTIVE, ctypes.byref(p_coll))
        if hr != 0 or not p_coll.value:
            raise OSError(f"EnumAudioEndpoints failed: 0x{hr & 0xFFFFFFFF:08X}")
        try:
            get_count = _com_vtable(p_coll, 3, ctypes.c_long, ctypes.POINTER(wintypes.UINT))
            item = _com_vtable(p_coll, 4, ctypes.c_long, wintypes.UINT, ctypes.POINTER(ctypes.c_void_p))
            count = wintypes.UINT(0)
            if get_count(p_coll, ctypes.byref(count)) != 0:
                return []
            for i in range(count.value):
                p_dev = ctypes.c_void_p()
                if item(p_coll, i, ctypes.byref(p_dev)) != 0 or not p_dev.value:
                    continue
                try:
                    dev_id = _get_device_id(p_dev)
                    name = _get_device_friendly_name(p_dev) or dev_id
                    if dev_id:
                        devices.append({
                            "id": dev_id,
                            "name": name,
                            "is_default": (dev_id == default_id),
                        })
                finally:
                    _com_release(p_dev)
        finally:
            _com_release(p_coll)
    finally:
        _com_release(p_enum)

    return devices


def set_default_audio_device(device_id: str) -> None:
    """Switch Windows default playback device for Console, Multimedia & Communications."""
    if os.name != "nt":
        raise OSError("Windows only.")
    if not device_id:
        raise ValueError("Empty audio device ID.")
    _co_init()
    p_pc = ctypes.c_void_p()
    hr = _ole32.CoCreateInstance(
        ctypes.byref(CLSID_PolicyConfigClient),
        None,
        CLSCTX_ALL,
        ctypes.byref(IID_IPolicyConfig),
        ctypes.byref(p_pc),
    )
    if hr != 0 or not p_pc.value:
        raise OSError(f"CoCreateInstance(PolicyConfigClient) failed: 0x{hr & 0xFFFFFFFF:08X}")
    try:
        set_default = _com_vtable(p_pc, 13, ctypes.c_long, wintypes.LPCWSTR, ctypes.c_int)
        for role in (E_CONSOLE, E_MULTIMEDIA, E_COMMUNICATIONS):
            hr = set_default(p_pc, device_id, role)
            if hr != 0:
                raise OSError(f"SetDefaultEndpoint(role={role}) failed: 0x{hr & 0xFFFFFFFF:08X}")
    finally:
        _com_release(p_pc)


def cycle_audio_devices(target_ids: list[str] | None = None) -> dict[str, Any]:
    """Cycle to the next active playback device in target_ids (or all active devices)."""
    active = list_audio_playback_devices()
    if not active:
        raise RuntimeError("No active Windows playback devices found.")

    active_by_id = {d["id"]: d for d in active}
    if target_ids:
        pool = [active_by_id[did] for did in target_ids if did in active_by_id]
        if not pool:
            pool = active
    else:
        pool = active

    cur_idx = -1
    for i, d in enumerate(pool):
        if d["is_default"]:
            cur_idx = i
            break
    nxt = pool[(cur_idx + 1) % len(pool)]
    set_default_audio_device(nxt["id"])
    return {"switched_to": {"id": nxt["id"], "name": nxt["name"]}, "pool_count": len(pool)}


# ---------------------------------------------------------------------------
# Macros persistence & AHK v2 script generation
# ---------------------------------------------------------------------------
def default_macros() -> list[dict[str, Any]]:
    return [
        {
            "id": "macro_audio_cycle",
            "name": "Cycle Audio Outputs",
            "enabled": True,
            "mod": 0x07,  # Ctrl + Shift + Alt
            "code": 0x3A, # F1
            "action": "audio_cycle",
            "params": {
                "device_ids": [],
                "show_toast": True,
            },
        }
    ]


def load_macros() -> list[dict[str, Any]]:
    if not os.path.isfile(MACROS_JSON):
        macros = default_macros()
        save_macros(macros, write_script=True)
        return macros
    try:
        with open(MACROS_JSON, "r", encoding="utf-8") as f:
            data = json.load(f)
        if isinstance(data, list):
            return data
        if isinstance(data, dict) and isinstance(data.get("macros"), list):
            return data["macros"]
    except Exception:
        pass
    return default_macros()


def save_macros(macros: list[dict[str, Any]], write_script: bool = True) -> str:
    os.makedirs(MACROS_DIR, exist_ok=True)
    with open(MACROS_JSON, "w", encoding="utf-8") as f:
        json.dump(macros, f, indent=2)
    script = generate_ahk_script(macros)
    if write_script:
        with open(AHK_SCRIPT_PATH, "w", encoding="utf-8-sig") as f:
            f.write(script)
    return script


def hotkey_prefix_for(mod_mask: int, key_code: int) -> str:
    mod_mask = int(mod_mask) & 0x0F
    key_code = int(key_code) & 0xFF
    prefix = ""
    if mod_mask & 0x01:
        prefix += "^"
    if mod_mask & 0x02:
        prefix += "+"
    if mod_mask & 0x04:
        prefix += "!"
    if mod_mask & 0x08:
        prefix += "#"
    key_name = HID_TO_AHK.get(key_code, "")
    if not key_name:
        return ""
    return f"{prefix}{key_name}"


def _ahk_str(s: str) -> str:
    """Escape a string literal for AutoHotkey v2 double quotes."""
    return (
        '"'
        + str(s)
        .replace("`", "``")
        .replace('"', '`"')
        .replace("\r\n", "`n")
        .replace("\n", "`n")
        .replace("\r", "`n")
        + '"'
    )


def generate_ahk_script(macros: list[dict[str, Any]]) -> str:
    lines: list[str] = [
        "#Requires AutoHotkey v2.0",
        "#SingleInstance Force",
        'A_IconTip := "Yiser-J6 Macros"',
        "",
        "; Auto-generated by Yiser-J6 Studio.",
        "; Edit rules in Studio (06 Macros tab) — changes overwrite this file.",
        "",
        "J6Toast(msg, ms := 1500) {",
        "    ToolTip(msg, A_ScreenWidth - 360, A_ScreenHeight - 110)",
        "    SetTimer(() => ToolTip(), -ms)",
        "}",
        "",
        "J6GetDeviceId(pDev) {",
        '    pId := 0',
        '    hr := ComCall(5, pDev, "Ptr*", &pId, "Int")',
        '    if (hr != 0 || !pId)',
        '        return ""',
        '    id := StrGet(pId, "UTF-16")',
        '    DllCall("ole32\\CoTaskMemFree", "Ptr", pId)',
        "    return id",
        "}",
        "",
        "J6GetDeviceName(pDev) {",
        "    pStore := 0",
        '    if (ComCall(4, pDev, "UInt", 0, "Ptr*", &pStore, "Int") != 0 || !pStore)',
        '        return ""',
        "    pkey := Buffer(20, 0)",
        '    DllCall("ole32\\CLSIDFromString", "WStr", "{A45C254E-DF1C-4EFD-8020-67D146A850E0}", "Ptr", pkey.Ptr)',
        '    NumPut("UInt", 14, pkey, 16)',
        "    pv := Buffer(24, 0)",
        '    name := ""',
        '    if (ComCall(5, pStore, "Ptr", pkey.Ptr, "Ptr", pv.Ptr, "Int") = 0) {',
        '        vt := NumGet(pv, 0, "UShort")',
        "        pStr := NumGet(pv, 8, \"Ptr\")",
        '        if (vt = 31 && pStr)',
        '            name := StrGet(pStr, "UTF-16")',
        '        DllCall("ole32\\PropVariantClear", "Ptr", pv.Ptr)',
        "    }",
        "    ObjRelease(pStore)",
        "    return name",
        "}",
        "",
        "J6CycleAudio(targetIds, showToast := true) {",
        '    devEnum := ComObject("{BCDE0395-E52F-467C-8E3D-C4579291692E}", "{A95664D2-9614-4F35-A746-DE8DB63617E6}")',
        '    defaultId := ""',
        "    pDef := 0",
        '    if (ComCall(4, devEnum, "Int", 0, "Int", 0, "Ptr*", &pDef, "Int") = 0 && pDef) {',
        "        defaultId := J6GetDeviceId(pDef)",
        "        ObjRelease(pDef)",
        "    }",
        "    pColl := 0",
        '    if (ComCall(3, devEnum, "Int", 0, "UInt", 1, "Ptr*", &pColl, "Int") != 0 || !pColl) {',
        '        if (showToast)',
        '            J6Toast("Audio: No playback devices found")',
        "        return",
        "    }",
        "    count := 0",
        '    ComCall(3, pColl, "UInt*", &count)',
        "    active := []",
        "    activeMap := Map()",
        "    Loop count {",
        "        pDev := 0",
        '        if (ComCall(4, pColl, "UInt", A_Index - 1, "Ptr*", &pDev, "Int") != 0 || !pDev)',
        "            continue",
        "        devId := J6GetDeviceId(pDev)",
        "        devName := J6GetDeviceName(pDev)",
        "        ObjRelease(pDev)",
        "        if (devId != \"\") {",
        "            item := { id: devId, name: (devName != \"\" ? devName : devId) }",
        "            active.Push(item)",
        "            activeMap[devId] := item",
        "        }",
        "    }",
        "    ObjRelease(pColl)",
        "    if (active.Length = 0) {",
        '        if (showToast)',
        '            J6Toast("Audio: No active playback devices")',
        "        return",
        "    }",
        "    pool := []",
        "    if (targetIds.Length > 0) {",
        "        for tid in targetIds {",
        "            if (activeMap.Has(tid))",
        "                pool.Push(activeMap[tid])",
        "        }",
        "    }",
        "    if (pool.Length = 0)",
        "        pool := active",
        "    curIdx := 0",
        "    for idx, item in pool {",
        "        if (item.id = defaultId) {",
        "            curIdx := idx",
        "            break",
        "        }",
        "    }",
        "    nextIdx := Mod(curIdx, pool.Length) + 1",
        "    nxt := pool[nextIdx]",
        '    pc := ComObject("{870AF99C-171D-4F9E-AF0D-E63DF40C2BC9}", "{F8679F50-850A-41CF-9C72-430F290290C8}")',
        "    Loop 3",
        '        ComCall(13, pc, "WStr", nxt.id, "Int", A_Index - 1)',
        "    if (showToast)",
        '        J6Toast("Audio → " nxt.name)',
        "}",
        "",
        "J6ToggleMicMute(showToast := true) {",
        "    try {",
        '        SoundSetMute(-1, , "Microphone")',
        '        muted := SoundGetMute(, "Microphone")',
        "        if (showToast)",
        '            J6Toast(muted ? "Mic: Muted" : "Mic: Live")',
        "    } catch as err {",
        "        if (showToast)",
        '            J6Toast("Mic mute failed: " err.Message)',
        "    }",
        "}",
        "",
    ]

    enabled_count = 0
    for m in macros:
        if not m.get("enabled", True):
            continue
        hk = hotkey_prefix_for(int(m.get("mod", 0)), int(m.get("code", 0)))
        if not hk:
            continue
        enabled_count += 1
        name = str(m.get("name") or f"Macro {enabled_count}").strip()
        action = str(m.get("action") or "custom_ahk")
        params = m.get("params") or {}

        lines.append(f"; {name}")
        lines.append(f"{hk}:: {{")

        if action == "audio_cycle":
            ids = [str(x) for x in (params.get("device_ids") or []) if x]
            arr = "[" + ", ".join(_ahk_str(x) for x in ids) + "]"
            toast_bool = "true" if params.get("show_toast", True) else "false"
            lines.append(f"    J6CycleAudio({arr}, {toast_bool})")
        elif action == "mic_mute":
            toast_bool = "true" if params.get("show_toast", True) else "false"
            lines.append(f"    J6ToggleMicMute({toast_bool})")
        elif action == "launch":
            target = str(params.get("target") or "").strip()
            args = str(params.get("args") or "").strip()
            if target:
                cmd = f"{target} {args}".strip() if args and not target.startswith(("http://", "https://")) else target
                lines.append(f"    Run({_ahk_str(cmd)})")
            else:
                lines.append('    J6Toast("No app/URL configured")')
        elif action == "command":
            cmd = str(params.get("command") or "").strip()
            hidden = bool(params.get("hidden", True))
            if cmd:
                ps_cmd = f'powershell.exe -NoProfile {"-WindowStyle Hidden " if hidden else ""}-Command {cmd}'
                if hidden:
                    lines.append(f'    Run({_ahk_str(ps_cmd)}, , "Hide")')
                else:
                    lines.append(f"    Run({_ahk_str(ps_cmd)})")
            else:
                lines.append('    J6Toast("No command configured")')
        elif action == "text":
            txt = str(params.get("text") or "")
            lines.append(f"    SendText({_ahk_str(txt)})")
        elif action == "window":
            op = str(params.get("op") or "always_on_top")
            if op == "always_on_top":
                lines.append('    WinSetAlwaysOnTop(-1, "A")')
                lines.append('    J6Toast("Toggled Always On Top")')
            elif op == "minimize":
                lines.append('    WinMinimize("A")')
            elif op == "maximize_toggle":
                lines.append('    if (WinGetMinMax("A") = 1)')
                lines.append('        WinRestore("A")')
                lines.append("    else")
                lines.append('        WinMaximize("A")')
            elif op == "close":
                lines.append('    WinClose("A")')
        else:  # custom_ahk
            code = str(params.get("code") or "").rstrip()
            if code:
                for cl in code.splitlines():
                    lines.append(f"    {cl}")
            else:
                lines.append('    J6Toast("Empty custom AHK macro")')

        lines.append("}")
        lines.append("")

    if enabled_count == 0:
        lines.append("; No enabled macros configured yet.")
        lines.append("")

    return "\r\n".join(lines)


# ---------------------------------------------------------------------------
# AutoHotkey v2 executable detection, process control & startup
# ---------------------------------------------------------------------------
def _is_ahk_v2(exe_path: str) -> bool:
    if not exe_path or not os.path.isfile(exe_path):
        return False
    lower = exe_path.lower()
    if "\\v2\\" in lower or "autohotkey64" in lower:
        return True
    try:
        out = subprocess.check_output(
            [
                "powershell.exe", "-NoProfile", "-Command",
                f"(Get-Item -LiteralPath '{exe_path}').VersionInfo.ProductVersion",
            ],
            text=True,
            stderr=subprocess.DEVNULL,
            timeout=5,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        ).strip()
        return out.startswith("2.")
    except Exception:
        return False


def find_ahk_v2() -> str | None:
    candidates = [
        r"C:\Program Files\AutoHotkey\v2\AutoHotkey64.exe",
        r"C:\Program Files\AutoHotkey\v2\AutoHotkey32.exe",
        os.path.join(os.environ.get("LOCALAPPDATA", ""), r"Programs\AutoHotkey\v2\AutoHotkey64.exe"),
        os.path.join(os.environ.get("LOCALAPPDATA", ""), r"Programs\AutoHotkey\v2\AutoHotkey32.exe"),
        r"C:\Program Files\AutoHotkey\AutoHotkey.exe",
        shutil.which("AutoHotkey64") or "",
        shutil.which("AutoHotkey") or "",
    ]
    for path in candidates:
        if path and os.path.isfile(path) and _is_ahk_v2(path):
            return path
    return None


def _pid_alive(pid: int) -> bool:
    if pid <= 0:
        return False
    try:
        out = subprocess.check_output(
            ["tasklist", "/FI", f"PID eq {pid}", "/FO", "CSV", "/NH"],
            text=True,
            stderr=subprocess.DEVNULL,
            timeout=4,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        return f'"{pid}"' in out and "autohotkey" in out.lower()
    except Exception:
        return False


def get_running_pid() -> int | None:
    if os.path.isfile(PID_FILE):
        try:
            pid = int(open(PID_FILE, "r", encoding="utf-8").read().strip())
            if _pid_alive(pid):
                return pid
        except Exception:
            pass
    if os.name == "nt":
        try:
            ps = (
                "Get-CimInstance Win32_Process | "
                "Where-Object { $_.Name -like 'AutoHotkey*' -and $_.CommandLine -like '*yiser_j6_macros.ahk*' } | "
                "Select-Object -First 1 -ExpandProperty ProcessId"
            )
            out = subprocess.check_output(
                ["powershell.exe", "-NoProfile", "-Command", ps],
                text=True,
                stderr=subprocess.DEVNULL,
                timeout=5,
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
            ).strip()
            if out.isdigit():
                pid = int(out)
                with open(PID_FILE, "w", encoding="utf-8") as f:
                    f.write(str(pid))
                return pid
        except Exception:
            pass
    return None


def stop_ahk() -> dict[str, Any]:
    stopped = []
    if os.name == "nt":
        try:
            ps = (
                "Get-CimInstance Win32_Process | "
                "Where-Object { $_.Name -like 'AutoHotkey*' -and $_.CommandLine -like '*yiser_j6_macros.ahk*' } | "
                "ForEach-Object { Stop-Process -Id $_.ProcessId -Force; $_.ProcessId }"
            )
            out = subprocess.check_output(
                ["powershell.exe", "-NoProfile", "-Command", ps],
                text=True,
                stderr=subprocess.DEVNULL,
                timeout=5,
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
            ).strip()
            stopped = [int(x) for x in out.splitlines() if x.strip().isdigit()]
        except Exception:
            pass
    if os.path.isfile(PID_FILE):
        try:
            pid = int(open(PID_FILE, "r", encoding="utf-8").read().strip())
            if pid not in stopped and _pid_alive(pid):
                subprocess.run(
                    ["taskkill", "/PID", str(pid), "/F"],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
                )
                stopped.append(pid)
        except Exception:
            pass
        try:
            os.remove(PID_FILE)
        except OSError:
            pass
    return {"stopped_pids": stopped}


def start_ahk() -> dict[str, Any]:
    exe = find_ahk_v2()
    if not exe:
        raise FileNotFoundError(
            "AutoHotkey v2 is not installed. Click 'Install AutoHotkey v2' to install it."
        )
    macros = load_macros()
    save_macros(macros, write_script=True)
    # SingleInstance Force handles reload, but stopping first guarantees a clean restart.
    stop_ahk()
    DETACHED_PROCESS = 0x00000008
    CREATE_NEW_PROCESS_GROUP = 0x00000200
    proc = subprocess.Popen(
        [exe, AHK_SCRIPT_PATH],
        cwd=MACROS_DIR,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        close_fds=True,
        creationflags=DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP,
    )
    time.sleep(0.35)
    if proc.poll() is not None:
        chk = subprocess.run(
            [exe, "/ErrorStdOut", AHK_SCRIPT_PATH],
            capture_output=True,
            text=True,
            timeout=5,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        err = (chk.stderr or chk.stdout or f"Exit code {proc.returncode}").strip()
        raise RuntimeError(f"AutoHotkey failed to start: {err}")
    with open(PID_FILE, "w", encoding="utf-8") as f:
        f.write(str(proc.pid))
    return {"pid": proc.pid, "exe": exe, "script_path": AHK_SCRIPT_PATH}


def get_startup_enabled() -> bool:
    return os.path.isfile(STARTUP_VBS)


def set_startup_enabled(enable: bool) -> bool:
    if not enable:
        if os.path.isfile(STARTUP_VBS):
            os.remove(STARTUP_VBS)
        return False
    exe = find_ahk_v2()
    if not exe:
        raise FileNotFoundError("Install AutoHotkey v2 before enabling Run at Startup.")
    os.makedirs(os.path.dirname(STARTUP_VBS), exist_ok=True)
    vbs = (
        'Set sh = CreateObject("WScript.Shell")\r\n'
        f'sh.Run """{exe}"" ""{AHK_SCRIPT_PATH}""", 0, False\r\n'
    )
    with open(STARTUP_VBS, "w", encoding="utf-8") as f:
        f.write(vbs)
    return True


def install_ahk_v2() -> dict[str, Any]:
    winget = shutil.which("winget")
    if winget:
        proc = subprocess.run(
            [
                winget,
                "install",
                "--id",
                "AutoHotkey.AutoHotkey",
                "--exact",
                "--accept-package-agreements",
                "--accept-source-agreements",
            ],
            capture_output=True,
            text=True,
            timeout=120,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        exe = find_ahk_v2()
        return {
            "method": "winget",
            "installed": bool(exe),
            "exe": exe or "",
            "exit_code": proc.returncode,
            "message": (
                f"AutoHotkey v2 installed at {exe}"
                if exe
                else (proc.stdout or proc.stderr or "winget finished; check AutoHotkey install.").strip()[:300]
            ),
        }
    webbrowser.open("https://www.autohotkey.com/")
    return {
        "method": "browser",
        "installed": False,
        "exe": "",
        "message": "Opened autohotkey.com — download & install AutoHotkey v2, then refresh status.",
    }


def get_status() -> dict[str, Any]:
    macros = load_macros()
    script = generate_ahk_script(macros)
    if not os.path.isfile(AHK_SCRIPT_PATH):
        try:
            with open(AHK_SCRIPT_PATH, "w", encoding="utf-8-sig") as f:
                f.write(script)
        except OSError:
            pass
    exe = find_ahk_v2()
    pid = get_running_pid()
    return {
        "ahk_installed": bool(exe),
        "ahk_exe": exe or "",
        "running": bool(pid),
        "pid": pid,
        "startup_enabled": get_startup_enabled(),
        "macros_dir": MACROS_DIR,
        "script_path": AHK_SCRIPT_PATH,
        "macros": macros,
        "script_preview": script,
    }
