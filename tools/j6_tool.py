"""Yiser-J6 Wireless Companion Tool (Config & BLE OTA Updater).

Talks to the remote's AE41/AE42 service over Bluetooth LE (no pairing required,
so your Kindle's bond stays untouched!).

How to put the remote in PC Config / OTA Mode:
  Triple-click the side power button (PA9). It disconnects from the Kindle and
  advertises openly for 3 minutes.

Usage:
  python tools/j6_tool.py                         # Interactive menu
  python tools/j6_tool.py --status                # Print remote info & config
  python tools/j6_tool.py --ota out/yiser_j6_cfw_ota.bin
"""
import argparse
import asyncio
import os
import struct
import sys
import zlib
from bleak import BleakClient, BleakScanner

AE41_UUID = "0000ae41-0000-1000-8000-00805f9b34fb"  # Write Without Response
AE42_UUID = "0000ae42-0000-1000-8000-00805f9b34fb"  # Notify

CMD_GET_INFO  = 0x01
CMD_GET_CFG   = 0x02
CMD_SET_CFG   = 0x03
CMD_RESET_CFG = 0x04
CMD_CTRL      = 0x05
CMD_OTA_BEGIN = 0x10
CMD_OTA_DATA  = 0x11
CMD_OTA_VERIFY= 0x12
CMD_OTA_APPLY = 0x13

STATUS_NAMES = {
    0: "OK",
    1: "Bad length",
    2: "Bad parameter",
    3: "Bad state",
    4: "Battery too low (<3.50V) — charge remote first!",
    5: "Flash error",
    6: "CRC mismatch",
}

CFG_FMT = "<IB6B6B6B6BHHBBBBH"  # 39 bytes packed (matches j6_cfg_t)
CFG_MAGIC = 0x4A364346
BUTTON_NAMES = ["Up (K0)", "Down (K1)", "Left (K2)", "Right (K3)", "Center (K4)", "Button 2 (K5)"]

HID_KEYS = {
    0x00: "None / Disabled",
    0x50: "Left Arrow",
    0x4F: "Right Arrow",
    0x52: "Up Arrow",
    0x51: "Down Arrow",
    0x28: "Enter",
    0x2C: "Space",
    0x29: "Escape",
    0x2A: "Backspace",
    0x2B: "Tab",
    0x4B: "Page Up",
    0x4E: "Page Down",
    0x4A: "Home",
    0x4D: "End",
    0x3A: "F1", 0x3B: "F2", 0x3C: "F3", 0x3D: "F4",
    0x3E: "F5", 0x3F: "F6", 0x40: "F7", 0x41: "F8",
    0x04: "A", 0x05: "B", 0x06: "C", 0x07: "D", 0x08: "E", 0x09: "F",
    0x0A: "G", 0x0B: "H", 0x0C: "I", 0x0D: "J", 0x0E: "K", 0x0F: "L",
    0x10: "M", 0x11: "N", 0x12: "O", 0x13: "P", 0x14: "Q", 0x15: "R",
    0x16: "S", 0x17: "T", 0x18: "U", 0x19: "V", 0x1A: "W", 0x1B: "X",
    0x1C: "Y", 0x1D: "Z",
    0x2E: "= / +", 0x2D: "- / _",
}


def key_label(code):
    return f"{HID_KEYS.get(code, f'HID 0x{code:02X}')} (0x{code:02X})"


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


class J6Client:
    def __init__(self, client: BleakClient):
        self.client = client
        self.seq = 0
        self.pending = {}

    def _on_notify(self, _sender, data: bytearray):
        if len(data) < 3:
            return
        cmd = data[0] & 0x7F
        seq = data[1]
        status = data[2]
        payload = bytes(data[3:])
        key = (cmd, seq)
        if key in self.pending and not self.pending[key].done():
            self.pending[key].set_result((status, payload))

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

    async def get_info(self):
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

    async def get_cfg(self):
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
        }

    async def set_cfg(self, cfg: dict):
        body = struct.pack(
            CFG_FMT[:-1],
            CFG_MAGIC,
            1,
            *cfg["short_key"],
            *cfg["short_mod"],
            *cfg["long_key"],
            *cfg["long_mod"],
            cfg["idle_sleep_sec"],
            cfg["disconn_sleep_sec"],
            cfg["wake_and_send"],
            cfg["tx_power"],
            cfg["flags"],
            0,
        )
        full = body + struct.pack("<H", crc16_ccitt(body))
        st, _ = await self.request(CMD_SET_CFG, full)
        if st != 0:
            raise RuntimeError(f"SET_CFG failed: {STATUS_NAMES.get(st, st)}")

    async def ota_flash(self, path: str):
        data = open(path, "rb").read()
        total = len(data)
        crc = zlib.crc32(data) & 0xFFFFFFFF
        print(f"File: {path} ({total:,} bytes, CRC32 = 0x{crc:08X})")

        st, _ = await self.request(CMD_OTA_BEGIN, b"J6OT" + struct.pack("<II", total, crc), timeout=10.0)
        if st != 0:
            raise RuntimeError(f"OTA_BEGIN failed: {STATUS_NAMES.get(st, st)}")

        chunk_size = 48  # fits safely inside standard MTU=64 ATT payload
        off = 0
        seq = 0
        retries = 0
        while off < total:
            # Clamp chunk so it never crosses a 256-byte page boundary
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
                    print(f"\nTimeout at {off}, retrying ({retries}/3)...")
                    continue
                if st != 0:
                    if len(pl) == 4:
                        remote_off = struct.unpack("<I", pl)[0]
                        print(f"\nSyncing offset {off} -> {remote_off}")
                        off = remote_off
                        continue
                    raise RuntimeError(f"OTA_DATA failed at {off}: {STATUS_NAMES.get(st, st)}")
            else:
                await self.client.write_gatt_char(
                    AE41_UUID, bytes([CMD_OTA_DATA, wire_seq]) + struct.pack("<I", off) + chunk, response=False
                )
                await asyncio.sleep(0.015)

            off = end_off
            pct = (off * 100.0) / total
            print(f"\rUploading: {off:6d}/{total} ({pct:5.1f}%)", end="", flush=True)

        print("\nVerifying CRC32 on remote flash...")
        st, pl = await self.request(CMD_OTA_VERIFY, timeout=15.0)
        got_crc = struct.unpack("<I", pl)[0] if len(pl) == 4 else 0
        if st != 0:
            raise RuntimeError(f"OTA_VERIFY failed: {STATUS_NAMES.get(st, st)} (got 0x{got_crc:08X})")
        print(f"Verified OK! CRC32 = 0x{got_crc:08X}")

        print("Applying firmware and rebooting remote (takes ~5 seconds)...")
        st, _ = await self.request(CMD_OTA_APPLY, struct.pack("<I", 0xA55A1234), timeout=5.0)
        if st != 0:
            raise RuntimeError(f"OTA_APPLY failed: {STATUS_NAMES.get(st, st)}")
        print("Done! Remote will reboot into the new firmware.")


def print_status(info, cfg):
    wk = BUTTON_NAMES[info["wake_key"]] if info["wake_key"] < 6 else "Power / Cold boot"
    print("\n=== KandleClack Status ===")
    print(f"Firmware       : v{info['version']}")
    print(f"Battery        : {info['vbat_mv'] / 1000:.2f} V ({info['vbat_pct']}%)")
    print(f"Last Wake From : {wk}")
    print(f"Config Mode    : {'ON' if info['cfg_mode'] else 'OFF'}")
    print(f"OTA Max Size   : {info['ota_max']:,} bytes")
    print(f"Sleep (conn.)  : {cfg['idle_sleep_sec']} s ({cfg['idle_sleep_sec']/60:.1f} min)")
    print(f"Sleep (discon.): {cfg['disconn_sleep_sec']} s")
    print(f"Wake-and-Send  : {'ON' if cfg['wake_and_send'] else 'OFF'}")
    print(f"TX Power Level : {cfg['tx_power']} / 10")
    print("\nButton Map:")
    for i, name in enumerate(BUTTON_NAMES):
        sk = key_label(cfg["short_key"][i])
        lk = key_label(cfg["long_key"][i]) if cfg["long_key"][i] else "Disabled (instant click)"
        print(f"  {name:14s}: short={sk:28s}  long={lk}")


async def find_j6(timeout: float = 45.0):
    print("Scanning for KandleClack / Yiser-J6...")
    print("(If it's paired to your Kindle, triple-click the side power button first.)")
    dev = await BleakScanner.find_device_by_filter(
        lambda d, adv: any(n in (d.name or adv.local_name or "").lower() for n in ("yiser-j6", "kandleclack")),
        timeout=timeout,
    )
    if not dev:
        raise RuntimeError("Could not find KandleClack. Make sure it's awake and in Config Mode (triple-click power).")
    print(f"Found {dev.name} ({dev.address}). Connecting...")
    return dev


def choose_hid_key(prompt: str, allow_disable: bool = False) -> int:
    print(f"\n{prompt}")
    items = [(c, n) for c, n in HID_KEYS.items() if allow_disable or c != 0]
    for idx, (c, n) in enumerate(items, 1):
        print(f"  {idx:2d}. {n} (0x{c:02X})")
    raw = input("Enter number (or hex like 0x50, blank to cancel): ").strip()
    if not raw:
        return -1
    if raw.lower().startswith("0x"):
        return int(raw, 16)
    return items[int(raw) - 1][0]


async def interactive_menu(j6: J6Client):
    while True:
        info = await j6.get_info()
        cfg = await j6.get_cfg()
        print_status(info, cfg)
        print("\n=== Menu ===")
        print("1. Customize a button (short & optional long press)")
        print("2. Power, sleep & Wake-and-Send settings")
        print("3. Wireless firmware update (BLE OTA)")
        print("4. Reset settings to factory defaults")
        print("5. Exit Config Mode (return to Kindle)")
        print("6. Put remote to sleep now")
        print("7. Quit")
        choice = input("Choose [1-7]: ").strip()

        if choice == "1":
            for i, name in enumerate(BUTTON_NAMES):
                print(f"  {i+1}. {name}")
            sel = input("Which button [1-6]: ").strip()
            if not sel.isdigit() or not (1 <= int(sel) <= 6):
                continue
            idx = int(sel) - 1
            sk = choose_hid_key(f"Short press key for {BUTTON_NAMES[idx]}:", allow_disable=False)
            if sk >= 0:
                cfg["short_key"][idx] = sk
                cfg["short_mod"][idx] = 0
            lk = choose_hid_key(f"Long press key for {BUTTON_NAMES[idx]}:", allow_disable=True)
            if lk >= 0:
                cfg["long_key"][idx] = lk
                cfg["long_mod"][idx] = 0
            await j6.set_cfg(cfg)
            print("Saved!")

        elif choice == "2":
            idle = input(f"Connected idle sleep minutes (0=never) [{cfg['idle_sleep_sec']//60}]: ").strip()
            if idle.isdigit():
                cfg["idle_sleep_sec"] = int(idle) * 60
            disc = input(f"Disconnected sleep seconds (0=never) [{cfg['disconn_sleep_sec']}]: ").strip()
            if disc.isdigit():
                cfg["disconn_sleep_sec"] = int(disc)
            ws = input(f"Wake-and-Send on first press (1=ON, 0=OFF) [{cfg['wake_and_send']}]: ").strip()
            if ws in ("0", "1"):
                cfg["wake_and_send"] = int(ws)
            tx = input(f"TX power 0 (lowest/most battery) .. 10 (max range) [{cfg['tx_power']}]: ").strip()
            if tx.isdigit() and 0 <= int(tx) <= 10:
                cfg["tx_power"] = int(tx)
            await j6.set_cfg(cfg)
            print("Saved & applied immediately!")

        elif choice == "3":
            default_ota = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "out", "yiser_j6_cfw_ota.bin")
            p = input(f"Path to OTA .bin [{default_ota}]: ").strip() or default_ota
            if not os.path.exists(p):
                print("File not found.")
                continue
            await j6.ota_flash(p)
            return

        elif choice == "4":
            await j6.request(CMD_RESET_CFG)
            print("Reset to defaults.")

        elif choice == "5":
            await j6.request(CMD_CTRL, bytes([3]))
            print("Returned to Kindle mode.")
            return

        elif choice == "6":
            await j6.request(CMD_CTRL, bytes([2]))
            print("Remote entering deep sleep.")
            return

        elif choice == "7":
            return


async def run(args):
    dev = await find_j6(timeout=args.timeout)
    async with BleakClient(dev) as client:
        j6 = J6Client(client)
        await j6.start()
        if args.disconn_sleep is not None or args.idle_sleep is not None or args.tx_power is not None:
            cfg = await j6.get_cfg()
            if args.disconn_sleep is not None:
                cfg["disconn_sleep_sec"] = args.disconn_sleep
            if args.idle_sleep is not None:
                cfg["idle_sleep_sec"] = args.idle_sleep
            if args.tx_power is not None:
                if not (0 <= args.tx_power <= 10):
                    raise ValueError("--tx-power must be between 0 and 10")
                cfg["tx_power"] = args.tx_power
            await j6.set_cfg(cfg)
            print("Saved & applied settings wirelessly!")
            print_status(await j6.get_info(), await j6.get_cfg())
        elif args.status:
            print_status(await j6.get_info(), await j6.get_cfg())
        elif args.ota:
            await j6.ota_flash(args.ota)
        else:
            await interactive_menu(j6)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--status", action="store_true", help="Print status and exit")
    ap.add_argument("--ota", help="Flash the given OTA .bin over Bluetooth and exit")
    ap.add_argument("--timeout", type=float, default=45.0, help="BLE scan timeout in seconds (default: 45)")
    ap.add_argument("--disconn-sleep", type=int, help="Set disconnected sleep timeout in seconds (0=never)")
    ap.add_argument("--idle-sleep", type=int, help="Set connected idle sleep timeout in seconds (0=never)")
    ap.add_argument("--tx-power", type=int, help="Set BLE TX power level (0..10)")
    args = ap.parse_args()
    asyncio.run(run(args))


if __name__ == "__main__":
    main()
