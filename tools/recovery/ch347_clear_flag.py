#!/usr/bin/env python3
"""Safe CH347 recovery tool: erases ONLY the 4 KB UPDATE_ALLOK flag sector at 0x1BF000.

Never touches BootHeader (0x000000), Bootloader (0x000200), stock App0 (0x010200),
or factory calibration parameters (0x1FD000..0x1FFFFF).

Usage:
  python ch347_clear_flag.py --dll path/to/CH347DLLA64.DLL --inspect
  python ch347_clear_flag.py --dll path/to/CH347DLLA64.DLL --erase
"""

from __future__ import annotations

import argparse
import ctypes as c
from pathlib import Path
import platform
import sys
import time

EXPECTED_JEDEC = bytes.fromhex("85 60 15")  # PUYA P25D16SH
UPDATE_FLAG_ADDR = 0x1BF000
UPDATE_FLAG_MAGIC = b"UPDATE_ALLOK"
SECTOR_SIZE = 4096


class SpiConfig(c.Structure):
    _layout_ = "ms"
    _pack_ = 1
    _fields_ = [
        ("mode", c.c_ubyte),
        ("clock", c.c_ubyte),
        ("byte_order", c.c_ubyte),
        ("interval_us", c.c_ushort),
        ("default_output", c.c_ubyte),
        ("chip_select", c.c_ulong),
        ("cs1_polarity", c.c_ubyte),
        ("cs2_polarity", c.c_ubyte),
        ("auto_deselect", c.c_ushort),
        ("select_delay_us", c.c_ushort),
        ("deselect_delay_us", c.c_ulong),
    ]


class Ch347Recovery:
    def __init__(self, dll_path: Path, cs: int = 1) -> None:
        self.index = 0
        self.cs = 0x80 | (cs - 1)
        self.dll = c.WinDLL(str(dll_path.resolve(strict=True)), use_last_error=True)
        ulong = c.c_ulong
        self._bind("CH347OpenDevice", c.c_void_p, ulong)
        self._bind("CH347CloseDevice", c.c_int, ulong)
        self._bind("CH347SetTimeout", c.c_int, ulong, ulong, ulong)
        self._bind("CH347SPI_Init", c.c_int, ulong, c.POINTER(SpiConfig))
        self._bind("CH347SPI_Read", c.c_int, ulong, ulong, ulong, c.POINTER(ulong), c.c_void_p)
        self._bind("CH347SPI_WriteRead", c.c_int, ulong, ulong, ulong, c.c_void_p)

    def _bind(self, name: str, restype, *argtypes) -> None:
        fn = getattr(self.dll, name)
        fn.restype = restype
        fn.argtypes = argtypes

    def __enter__(self) -> "Ch347Recovery":
        h = self.dll.CH347OpenDevice(self.index)
        if h in (None, c.c_void_p(-1).value):
            raise OSError(f"CH347OpenDevice failed (WinError {c.get_last_error()})")
        if not self.dll.CH347SetTimeout(self.index, 3000, 3000):
            raise OSError("CH347SetTimeout failed")
        cfg = SpiConfig(mode=0, clock=7, byte_order=1, default_output=0)  # 468.75 kHz
        if not self.dll.CH347SPI_Init(self.index, c.byref(cfg)):
            raise OSError("CH347SPI_Init failed")
        return self

    def __exit__(self, *_exc) -> None:
        self.dll.CH347CloseDevice(self.index)

    def xfer(self, tx: bytes) -> bytes:
        buf = (c.c_ubyte * len(tx))(*tx)
        if not self.dll.CH347SPI_WriteRead(self.index, self.cs, len(tx), buf):
            raise OSError(f"CH347SPI_WriteRead failed for {tx.hex(' ')}")
        return bytes(buf)

    def read_cmd(self, cmd: bytes, rx_len: int) -> bytes:
        buf = (c.c_ubyte * max(len(cmd), rx_len))()
        buf[: len(cmd)] = cmd
        length = c.c_ulong(rx_len)
        ok = self.dll.CH347SPI_Read(self.index, self.cs, len(cmd), c.byref(length), buf)
        if not ok or length.value != rx_len:
            raise OSError(f"CH347SPI_Read failed ({length.value}/{rx_len})")
        return bytes(buf[:rx_len])

    def jedec(self) -> bytes:
        return self.read_cmd(b"\x9f", 3)

    def read_status(self) -> int:
        return self.xfer(b"\x05\x00")[1]

    def read_flash(self, addr: int, length: int) -> bytes:
        return self.read_cmd(b"\x03" + addr.to_bytes(3, "big"), length)

    def read_flag_sector(self) -> bytes:
        return b"".join(self.read_flash(UPDATE_FLAG_ADDR + offset, 512)
                        for offset in range(0, SECTOR_SIZE, 512))

    def erase_update_flag_sector(self) -> None:
        # 1. Write Enable (0x06) and verify WEL bit (bit 1)
        self.xfer(b"\x06")
        sr = self.read_status()
        if (sr & 0x02) == 0:
            raise RuntimeError(f"Flash Write Enable failed (SR=0x{sr:02X})")

        # 2. 4 KB Sector Erase ONLY at hardcoded UPDATE_FLAG_ADDR (0x1BF000)
        self.xfer(b"\x20" + UPDATE_FLAG_ADDR.to_bytes(3, "big"))

        # 3. Poll WIP (bit 0) until clear
        deadline = time.monotonic() + 3.0
        while time.monotonic() < deadline:
            sr = self.read_status()
            if (sr & 0x01) == 0:
                return
            time.sleep(0.01)
        raise TimeoutError(f"Flash erase timed out (SR=0x{sr:02X})")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument(
        "--dll",
        type=Path,
        required=True,
        help="Path to CH347DLLA64.DLL",
    )
    ap.add_argument("--cs", type=int, choices=(1, 2), default=1)
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--inspect", action="store_true", help="Read JEDEC and 0x1BF000 without erasing (default)")
    mode.add_argument("--erase", action="store_true", help="Erase ONLY 4 KB sector 0x1BF000")
    ap.add_argument("--yes", action="store_true", help="Skip interactive confirmation")
    args = ap.parse_args()

    if platform.system() != "Windows":
        ap.error("CH347 recovery uses the WCH Windows DLL. Run this command on a Windows PC.")

    with Ch347Recovery(args.dll, args.cs) as ch:
        jedec = ch.jedec()
        print(f"JEDEC ID   : {jedec.hex(' ').upper()} (expected {EXPECTED_JEDEC.hex(' ').upper()})")
        if jedec != EXPECTED_JEDEC:
            print("[ERROR] JEDEC mismatch — check SOP-8 clip seating! Aborting.", file=sys.stderr)
            return 2

        before = ch.read_flash(UPDATE_FLAG_ADDR, 32)
        print(f"0x{UPDATE_FLAG_ADDR:06X} before: {before.hex(' ')}")
        print(f"ASCII      : {before[:16]!r}")

        if not args.erase:
            return 0
        if not before.startswith(UPDATE_FLAG_MAGIC):
            print("UPDATE_ALLOK is absent. The bootloader should already select stock App0.")
            return 0

        if not args.yes:
            ans = input("Type 'YES' to erase 4 KB sector 0x1BF000 (returns to stock App0): ").strip()
            if ans != "YES":
                print("Aborted.")
                return 1

        print("Erasing 0x1BF000 (4 KB)...")
        ch.erase_update_flag_sector()
        after = ch.read_flag_sector()
        if ch.jedec() != EXPECTED_JEDEC:
            print("[ERROR] JEDEC changed during verification. Check the clip and inspect the chip again.", file=sys.stderr)
            return 2
        if after == b"\xff" * SECTOR_SIZE:
            print("SUCCESS: verified all 4096 bytes at 0x1BF000 are 0xFF. Remove the clip before powering on.")
            return 0
        print("[ERROR] 0x1BF000 not all 0xFF after erase!", file=sys.stderr)
        return 3


if __name__ == "__main__":
    raise SystemExit(main())
