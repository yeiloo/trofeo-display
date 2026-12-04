#!/usr/bin/env python3
"""Render the standby status page animation on a computer, without a screen.

Builds firmware/tests/standby_preview.c with the real firmware/src/standby.c, then
writes an animated GIF (half size by default), a full-size still and a contact sheet.
The harness scripts the status: new image counting down (0-6 s), waiting for a host
(6-12 s), High-Speed host connected (12 s on).

  python tools/standby_preview.py --out-dir /tmp/standby [--full-size]
"""

from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
FW = ROOT / "firmware"
W, H = 1920, 462


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out-dir", type=Path, required=True)
    ap.add_argument("--seconds", type=int, default=20)
    ap.add_argument("--full-size", action="store_true", help="GIF at 1920x462 instead of half size")
    args = ap.parse_args()
    args.out_dir.mkdir(parents=True, exist_ok=True)
    cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "standby_preview"
        raw = Path(tmp) / "frames.raw"
        subprocess.run([cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-DTDOF_HOST_TEST",
                        f"-I{FW / 'include'}", str(FW / "tests" / "standby_preview.c"),
                        str(FW / "src" / "standby.c"), "-o", str(exe)], check=True)
        subprocess.run([str(exe), str(raw), str(args.seconds * 24)], check=True)
        frames = np.fromfile(raw, dtype="<u2").reshape(-1, H, W)

    r = ((frames >> 11) & 31).astype(np.uint8)
    g = ((frames >> 5) & 63).astype(np.uint8)
    b = (frames & 31).astype(np.uint8)
    rgb = np.stack([r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2], axis=-1)

    size = (W, H) if args.full_size else (W // 2, H // 2)
    images = [Image.fromarray(f).resize(size, Image.LANCZOS) for f in rgb[::2]]
    gif = args.out_dir / "standby-status.gif"
    images[0].save(gif, save_all=True, append_images=images[1:], duration=83, loop=0, optimize=True)
    stills = {"confirm": 2 * 24 + 12, "waiting": 8 * 24 + 12, "connected": 14 * 24 + 10}
    for name, i in stills.items():
        if i < len(rgb):
            Image.fromarray(rgb[i]).save(args.out_dir / f"standby-{name}.png")
    print(f"{len(frames)} frames -> {gif}; stills: {', '.join(stills)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
