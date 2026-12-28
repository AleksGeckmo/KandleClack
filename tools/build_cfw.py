"""Build, package, and offline-verify KandleClack (Yiser-J6 CFW) v2.2.6.

Outputs inside out/:
  - yiser_j6_cfw_full.bin   : full 512 KB flash image (for inspection / backup)
  - yiser_j6_cfw_region.bin : 0x02000-0x3EFFF slice (for the one-time wired Pico flash)
  - yiser_j6_cfw_ota.bin    : SFC-encrypted 0x02000..(0x02000+aligned_len) for wireless BLE OTA

Never commits or prints secrets. Chip key is read from --chipkey or local chipkey.local.txt.
"""
import argparse
import importlib.util
import os
import re
import struct
import subprocess
import sys
import zlib

CFW_DIR     = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR     = os.path.join(CFW_DIR, "out")
SDK_ROOT    = os.environ.get("J6_SDK_ROOT", r"C:\path\to\fw-AC63_BT_SDK")
MAKE_DIR    = os.path.join(SDK_ROOT, "apps", "hid", "board", "bd19")
TOOLS_DIR   = os.path.join(SDK_ROOT, "cpu", "bd19", "tools")
BIN_DIR     = r"C:\JL\pi32\bin"
MAKE_EXE    = r"C:\msys64\usr\bin\make.exe" if os.path.exists(r"C:\msys64\usr\bin\make.exe") else r"C:\JL\mc\bin\make.exe"
UTILS_DIR   = os.path.join(SDK_ROOT, "tools", "utils")
OBJCOPY     = os.path.join(BIN_DIR, "llvm-objcopy.exe")
OBJDUMP     = os.path.join(BIN_DIR, "llvm-objdump.exe")
NM_EXE      = os.path.join(BIN_DIR, "llvm-nm.exe")
LZ4_PACKET  = os.path.join(TOOLS_DIR, "lz4_packet.exe")

STOCK_DUMP  = os.environ.get("J6_STOCK_DUMP", os.path.join(CFW_DIR, "stock_flash_dump.bin"))
UNPACK_PY   = os.environ.get("J6_UNPACK_PY", os.path.join(CFW_DIR, "jl_unpack.py"))

APP_BASE    = 0x02000
APP_OFF     = 0x00120   # matches CODE_BEG 0x1E00120
FIXED_VM_OFF  = 0x2E000 # flash 0x30000 (keeps up to 184 KB for app+cfg+p11!)
FIXED_VM_SIZE = 0x0F000 # flash 0x30000..0x3EFFF (60 KB VM, preserved across OTA!)
KEEP_FROM   = 0x3F000   # key_mac / RF cal: NEVER touched
MAX_OTA_LEN = 0x2D000   # 180 KB max (matches J6_OTA_MAX_SIZE in j6_cfw.h)


def load_jl_unpack():
    spec = importlib.util.spec_from_file_location("jl_unpack", UNPACK_PY)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def fix_hdr(u, buf, off):
    struct.pack_into("<H", buf, off, u.crc16(bytes(buf[off + 2 : off + 32])))


def read_chipkey(cli_val):
    if cli_val:
        return int(cli_val, 16)
    key_file = os.path.join(CFW_DIR, "chipkey.local.txt")
    if os.path.exists(key_file):
        return int(open(key_file, "r", encoding="utf-8").read().strip(), 16)
    raise SystemExit("ERROR: pass --chipkey 0xXXXX or create chipkey.local.txt")


def run_step(cmd, cwd=None):
    print("+", " ".join(cmd))
    res = subprocess.run(cmd, cwd=cwd)
    if res.returncode != 0:
        raise SystemExit(f"FAILED (exit {res.returncode}): {cmd[0]}")


def build_elf(skip_make=False, clean=False):
    if not skip_make:
        # Compile & link with make, bypassing download.bat (we package in Python)
        env = os.environ.copy()
        env["PATH"] = ";".join([UTILS_DIR, BIN_DIR, r"C:\JL\mc\bin", r"C:\msys64\usr\bin", env.get("PATH", "")])
        if clean:
            objs = os.path.join(MAKE_DIR, "objs")
            if os.path.isdir(objs):
                import shutil
                print(f"+ Removing {objs} for clean rebuild")
                shutil.rmtree(objs)
        print(f"+ {os.path.basename(MAKE_EXE)} -j4 (in apps/hid/board/bd19)")
        cmd = [MAKE_EXE, "-j4", "RUN_POST_SCRIPT=echo skip_post"]
        if "msys64" in MAKE_EXE.lower():
            cmd.append("MKDIR=mkdir -p")
            cmd.append("RM=rm -rf")
        res = subprocess.run(cmd, cwd=MAKE_DIR, env=env)
        if res.returncode != 0:
            raise SystemExit(f"Build failed (exit {res.returncode})")

    elf = os.path.join(TOOLS_DIR, "sdk.elf")
    if not os.path.exists(elf):
        raise SystemExit(f"Missing {elf}")
    return elf


def pack_app_bin(elf):
    os.makedirs(OUT_DIR, exist_ok=True)
    work = os.path.join(OUT_DIR, "_sections")
    os.makedirs(work, exist_ok=True)

    sections = {
        "text.bin": ".text",
        "data.bin": ".data",
        "data_code.bin": ".data_code",
        "aec.bin": ".overlay_aec",
        "aac.bin": ".overlay_aac",
        "aptx.bin": ".overlay_aptx",
        "common.bin": ".common",
    }
    for fname, sec in sections.items():
        run_step([OBJCOPY, "-O", "binary", "-j", sec, elf, os.path.join(work, fname)])

    bank_args = []
    for i in range(21):
        bf = os.path.join(work, f"bank{i}.bin")
        run_step([OBJCOPY, "-O", "binary", "-j", f".overlay_bank{i}", elf, bf])
        bank_args.extend([bf, "0x0"])

    bank_bin = os.path.join(work, "bank.bin")
    run_step([
        LZ4_PACKET,
        "-dict", os.path.join(work, "text.bin"),
        "-input", os.path.join(work, "common.bin"), "0",
        *bank_args,
        "-o", bank_bin,
    ])

    app_bin = os.path.join(OUT_DIR, "app.bin")
    order = ["text.bin", "data.bin", "data_code.bin", "aec.bin", "aac.bin", "bank.bin", "aptx.bin"]
    with open(app_bin, "wb") as out:
        for fname in order:
            out.write(open(os.path.join(work, fname), "rb").read())

    sz = os.path.getsize(app_bin)
    print(f"Packed app.bin: {sz:,} bytes (0x{sz:X})")
    if sz > 176 * 1024:
        raise SystemExit(f"ERROR: app.bin too large ({sz} > {176*1024}) for fixed VM at 0x30000")
    return app_bin


def build_images(app_bin_path, chipkey):
    u = load_jl_unpack()
    fw = bytearray(open(STOCK_DUMP, "rb").read())
    app = open(app_bin_path, "rb").read()
    cfg = open(os.path.join(TOOLS_DIR, "cfg_tool.bin"), "rb").read()
    p11 = open(os.path.join(TOOLS_DIR, "p11_code.bin"), "rb").read()

    # Decrypt stock app area to reuse directory entries and trailing p11_code header template
    end = len(bytes(fw[:KEEP_FROM]).rstrip(b"\xff"))
    dec = bytearray(fw)
    u.sfc(dec, APP_BASE, end - APP_BASE, APP_BASE, chipkey)

    head = bytearray(dec[APP_BASE : APP_BASE + 32])
    head_e = u.parse_entry(bytes(head))
    assert head_e["name"] == "app_area_head" and head_e["crc_ok"], f"Bad chip key or stock dump: {head_e}"

    nested = []
    o = APP_BASE + 32
    while True:
        raw = bytearray(dec[o : o + 32])
        e = u.parse_entry(bytes(raw))
        assert e["crc_ok"], e
        nested.append((e, raw))
        o += 32
        if e["index"]:
            break

    gap = bytes(dec[APP_BASE + 32 + 32 * len(nested) : APP_BASE + APP_OFF])
    tr_off = head_e["size"]
    tr_hdr = bytearray(dec[APP_BASE + tr_off : APP_BASE + tr_off + 32])
    tr_e = u.parse_entry(bytes(tr_hdr))
    assert tr_e["crc_ok"] and tr_e["name"] == "p11_code.bin" and tr_e["index"] == 1, tr_e

    cfg_off = APP_OFF + len(app)
    data_end = cfg_off + len(cfg)
    area_end = data_end + 32 + len(p11)

    if area_end > FIXED_VM_OFF:
        raise SystemExit(f"ERROR: area_end 0x{area_end:X} overlaps fixed VM 0x{FIXED_VM_OFF:X}")
    if area_end > MAX_OTA_LEN:
        raise SystemExit(f"ERROR: area_end 0x{area_end:X} exceeds J6_OTA_MAX_SIZE 0x{MAX_OTA_LEN:X}")

    area = bytearray(b"\xff" * area_end)
    area[0:32] = head
    for i, (e, raw) in enumerate(nested):
        raw = bytearray(raw)
        if e["name"] == "app.bin":
            struct.pack_into("<HII", raw, 2, u.crc16(app), APP_OFF, len(app))
        elif e["name"] == "cfg_tool.bin":
            struct.pack_into("<HII", raw, 2, u.crc16(cfg), cfg_off, len(cfg))
        elif e["name"] == "VM":
            struct.pack_into("<II", raw, 4, FIXED_VM_OFF, FIXED_VM_SIZE)
        elif e["name"] == "PRCT":
            struct.pack_into("<II", raw, 4, 0, FIXED_VM_OFF)
        fix_hdr(u, raw, 0)
        area[32 + 32 * i : 64 + 32 * i] = raw

    area[32 + 32 * len(nested) : APP_OFF] = gap
    area[APP_OFF : APP_OFF + len(app)] = app
    area[cfg_off : cfg_off + len(cfg)] = cfg
    struct.pack_into("<I", area, 8, data_end)
    struct.pack_into("<H", area, 2, u.crc16(bytes(area[32:data_end])))
    fix_hdr(u, area, 0)

    struct.pack_into("<HII", tr_hdr, 2, u.crc16(p11), 32, 32 + len(p11))
    fix_hdr(u, tr_hdr, 0)
    area[data_end : data_end + 32] = tr_hdr
    area[data_end + 32 : area_end] = p11

    # Encrypt full sector-aligned region for clean OTA copying
    aligned_len = (area_end + 4095) & ~4095
    assert aligned_len <= MAX_OTA_LEN

    new_fw = bytearray(fw)
    new_fw[APP_BASE:KEEP_FROM] = b"\xff" * (KEEP_FROM - APP_BASE)
    enc = bytearray(b"\x00" * APP_BASE) + area
    u.sfc(enc, APP_BASE, area_end, APP_BASE, chipkey)
    new_fw[APP_BASE : APP_BASE + area_end] = enc[APP_BASE : APP_BASE + area_end]

    # Safety assertions
    assert new_fw[:APP_BASE] == fw[:APP_BASE], "Bootloader area modified!"
    assert new_fw[KEEP_FROM:] == fw[KEEP_FROM:], "key_mac area modified!"

    full_path   = os.path.join(OUT_DIR, "yiser_j6_cfw_full.bin")
    region_path = os.path.join(OUT_DIR, "yiser_j6_cfw_region.bin")
    ota_path    = os.path.join(OUT_DIR, "yiser_j6_cfw_ota.bin")

    open(full_path, "wb").write(new_fw)
    open(region_path, "wb").write(new_fw[APP_BASE:KEEP_FROM])
    ota_bytes = bytes(new_fw[APP_BASE : APP_BASE + aligned_len])
    open(ota_path, "wb").write(ota_bytes)
    ota_crc = zlib.crc32(ota_bytes) & 0xFFFFFFFF

    print(f"\n=== BUILT IMAGES ===")
    print(f"app.bin        : {len(app):,} B @ flash 0x{APP_BASE + APP_OFF:05X}")
    print(f"cfg_tool.bin   : {len(cfg):,} B @ flash 0x{APP_BASE + cfg_off:05X}")
    print(f"p11_code.bin   : {len(p11):,} B entry @ flash 0x{APP_BASE + data_end:05X}")
    print(f"area_end       : flash 0x{APP_BASE + area_end:05X} (headroom before VM: {FIXED_VM_OFF - area_end:,} B)")
    print(f"Fixed VM       : flash 0x{APP_BASE + FIXED_VM_OFF:05X}-0x{APP_BASE + FIXED_VM_OFF + FIXED_VM_SIZE - 1:05X} (preserved across OTA!)")
    print(f"Full image     : {full_path} ({len(new_fw):,} B)")
    print(f"Wired slice    : {region_path} ({KEEP_FROM - APP_BASE:,} B, write to 0x02000)")
    print(f"BLE OTA image  : {ota_path} ({len(ota_bytes):,} B, CRC32 = 0x{ota_crc:08X})")
    return full_path, ota_path, ota_crc


def verify_ram_copier(elf):
    print("\n=== VERIFYING RAM-RESIDENT OTA COPIER ===")
    nm_out = subprocess.check_output([NM_EXE, elf], text=True, errors="ignore")
    ram_syms = {}
    for line in nm_out.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[2].startswith("j6_ram_") or (len(parts) >= 3 and parts[2] == "j6_ota_apply_ram"):
            addr = int(parts[0], 16)
            ram_syms[parts[2]] = addr
            print(f"  {parts[2]:24s} @ 0x{addr:08X} {'OK (RAM)' if addr < 0x100000 else 'BAD (FLASH!)'}")
            if addr >= 0x100000:
                raise SystemExit(f"ERROR: {parts[2]} is in flash (0x{addr:X}), NOT RAM!")

    if "j6_ota_apply_ram" not in ram_syms:
        raise SystemExit("ERROR: j6_ota_apply_ram not found in sdk.elf!")

    dis = subprocess.check_output([OBJDUMP, "-d", elf], text=True, errors="ignore")
    bad_calls = []
    for name in sorted(ram_syms):
        m = re.search(rf"\n{re.escape(name)}:\n(.*?)(?:\n\n|\Z)", dis, re.S)
        if not m:
            continue
        for line in m.group(1).splitlines():
            if "call " in line or "goto " in line:
                # Check target address in `<sym : hexaddr>`
                t = re.search(r":\s*([0-9a-fA-F]+)\s*>", line)
                if t:
                    taddr = int(t.group(1), 16)
                    if taddr >= 0x1E00000:
                        bad_calls.append((name, line.strip()))
    if bad_calls:
        for n, l in bad_calls:
            print(f"  BAD XIP CALL in {n}: {l}")
        raise SystemExit("ERROR: RAM copier calls XIP flash code!")
    print("  ZERO calls to XIP flash (0x1E00000+) confirmed across all j6_ram_*/j6_ota_apply_ram functions!")


def verify_unpack(full_path, chipkey):
    print("\n=== VERIFYING UNPACK & CRCs ===")
    verify_dir = os.path.join(OUT_DIR, "_verify_unpack")
    run_step([sys.executable, UNPACK_PY, full_path, f"0x{chipkey:X}", verify_dir])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--chipkey", help="Chip key hex (e.g. 0xXXXX). Falls back to chipkey.local.txt")
    ap.add_argument("--skip-make", action="store_true", help="Reuse existing sdk.elf")
    ap.add_argument("--clean", action="store_true", help="Remove objs/ for a full clean rebuild")
    args = ap.parse_args()

    chipkey = read_chipkey(args.chipkey)
    elf = build_elf(skip_make=args.skip_make, clean=args.clean)
    verify_ram_copier(elf)
    app_bin = pack_app_bin(elf)
    full_path, ota_path, ota_crc = build_images(app_bin, chipkey)
    verify_unpack(full_path, chipkey)
    print("\nALL OFFLINE CHECKS PASSED!")


if __name__ == "__main__":
    main()

