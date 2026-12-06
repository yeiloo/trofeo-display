#!/usr/bin/env python3
"""Cross-platform build script for Trofeo Vision ARM926EJ-S bare-metal firmware."""

from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import struct
import subprocess
import sys

FW_DIR = Path(__file__).resolve().parent
BUILD_DIR = FW_DIR / "build"
LINKER_SCRIPT = FW_DIR / "linker" / "gp328xxa_ddr.ld"
SOURCES = [
    FW_DIR / "src" / "start.S",
    FW_DIR / "src" / "uart.c",
    FW_DIR / "src" / "spiflash.c",
    FW_DIR / "src" / "pwm_bl.c",
    FW_DIR / "src" / "profile.c",
    FW_DIR / "src" / "cache.c",
    FW_DIR / "src" / "settings.c",
    FW_DIR / "src" / "boot_ab.c",
    FW_DIR / "src" / "display.c",
    FW_DIR / "src" / "dashboard.c",
    FW_DIR / "src" / "standby.c",
    FW_DIR / "src" / "frame_rect.c",
    FW_DIR / "src" / "jpeg.c",
    FW_DIR / "src" / "usbd.c",
    FW_DIR / "src" / "proto.c",
    FW_DIR / "src" / "main.c",
]

CFLAGS = [
    "-mcpu=arm926ej-s",
    "-marm",
    "-O2",
    "-g",
    "-Wall",
    "-Wextra",
    "-ffreestanding",
    "-fno-builtin",
    "-fno-exceptions",
    "-nostdlib",
    f"-I{FW_DIR / 'include'}",
]


def find_tool(name: str, toolchain_bin: Path | None) -> str:
    search_dirs: list[Path] = []
    if toolchain_bin is not None:
        search_dirs.append(toolchain_bin)
    # Auto-detect standard macOS Homebrew locations.
    search_dirs.extend([
        Path("/opt/homebrew/bin"),
        Path("/usr/local/bin"),
    ])
    for d in search_dirs:
        for suffix in ("", ".exe"):
            cand = d / f"{name}{suffix}"
            if cand.is_file():
                return str(cand)
    found = shutil.which(name)
    if found:
        return found
    raise FileNotFoundError(
        f"Required ARM toolchain binary '{name}' not found on PATH. "
        "Install Arm GNU Toolchain (arm-none-eabi) or pass --toolchain-bin <dir>."
    )


def build(toolchain_bin: Path | None, target_name: str, cache_mode: str = "full",
          usb_diag: bool = False) -> None:
    gcc = find_tool("arm-none-eabi-gcc", toolchain_bin)
    objcopy = find_tool("arm-none-eabi-objcopy", toolchain_bin)
    size = find_tool("arm-none-eabi-size", toolchain_bin)

    BUILD_DIR.mkdir(parents=True, exist_ok=True)
    elf_path = BUILD_DIR / f"{target_name}.elf"
    map_path = BUILD_DIR / f"{target_name}.map"
    bin_path = BUILD_DIR / f"{target_name}.bin"
    ota_path = BUILD_DIR / f"{target_name}.ota.bin"

    cmd = [
        gcc,
        *CFLAGS,
        f"-DTDOF_CACHE_MODE={('off', 'instruction', 'full').index(cache_mode)}",
        *(["-DTDOF_USB_DIAG=1"] if usb_diag else []),
        "-T",
        str(LINKER_SCRIPT),
        f"-Wl,-Map={map_path}",
        "-Wl,--gc-sections",
        *[str(s) for s in SOURCES],
        "-lgcc",
        "-o",
        str(elf_path),
    ]
    print("+", " ".join(cmd))
    subprocess.run(cmd, check=True)

    subprocess.run([objcopy, "-O", "binary", str(elf_path), str(bin_path)], check=True)
    subprocess.run([size, str(elf_path)], check=True)

    raw = bin_path.read_bytes()
    # Pad raw binary to 512-byte sector boundary (min 2048 B) for clean Bootloader/OTA sector alignment
    padded_len = max(2048, ((len(raw) + 511) // 512) * 512)
    if len(raw) < padded_len:
        raw = raw + bytes(padded_len - len(raw))
        bin_path.write_bytes(raw)
    checksum = sum(raw) & 0xFFFFFFFF
    ota_path.write_bytes(raw + struct.pack(">I", checksum))
    print(f"Built raw : {bin_path} ({len(raw)} bytes, 512B aligned)")
    print(f"Built OTA : {ota_path} ({len(raw) + 4} bytes, BE32 sum=0x{checksum:08X})")


def main() -> int:
    ap = argparse.ArgumentParser(description="Build Trofeo Vision ARM926EJ-S firmware")
    ap.add_argument("--toolchain-bin", type=Path, default=None, help="Path to arm-none-eabi bin/")
    ap.add_argument("--name", default=None,
                    help="Output artifact stem (default: trofeo_fw, or trofeo_fw_usbdiag with --usb-diag)")
    ap.add_argument("--cache-mode", choices=("off", "instruction", "full"), default="full",
                    help="ARM926EJ-S cache/MMU mode (default: full)")
    ap.add_argument("--usb-diag", action="store_true",
                    help="USB diagnostic build for 1.1 bring-up (buffered UART event log; not for release)")
    args = ap.parse_args()
    name = args.name or ("trofeo_fw_usbdiag" if args.usb_diag else "trofeo_fw")
    try:
        build(args.toolchain_bin, name, args.cache_mode, args.usb_diag)
        return 0
    except Exception as exc:
        print(f"[ERROR] {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
