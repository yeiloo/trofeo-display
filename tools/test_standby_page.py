#!/usr/bin/env python3
"""Hardware check of the standby status page (TDOF-DISP-0.15+), by scanout readback.

Installs the image with SELF_OTA and, before confirming it, reads the buffer on
scanout and compares it with the page rendered on this computer from the same
firmware/src/standby.c (firmware/tests/standby_preview.c). The breathing dot, the
bottom-line sweep and the countdown digits move, so they are masked; the countdown is
read by matching renders for each value. Then it checks:

  1. new image, not confirmed  -> "NEW FIRMWARE - CONFIRM WITHIN N S"
  2. after CONFIRM_BOOT        -> "USB CONNECTED - HIGH SPEED"
  3. the dot keeps breathing (its colour changes between reads)
  4. a host frame, then the idle timeout -> back to the status page
  5. FILL stays while the host is connected ...
  6. ... and gives way to the status page after the host leaves (EP0 re-attach)
  7. the Bulk IN packet limit is back to 512 after the re-attach (EP0 diagnostics)
  8. a Bulk benchmark that never presents a frame -> status page again after 5 s
  9. capability bit 9 (public API v1)

  PYTHONPATH=host python tools/test_standby_page.py firmware/build/trofeo_fw.bin [--output result.json]
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import time

import numpy as np

import usb.util

from trofeo.ly_protocol import claim_trofeo_usb, list_usb_devices
from trofeo.open_protocol import (
    CAP_API_V1, CONFIG_KEY_IDLE_TIMEOUT_MS, FB_ADDRS, OpenTrofeoDevice, request_usb_diag,
)

ROOT = Path(__file__).resolve().parents[1]
FW = ROOT / "firmware"
W, H, STRIDE = 1920, 462, 544
TFT_ADDR_REG = 0xD05001E0
OPEN_ID = (0x0416, 0x540F)
STATES = {"confirm": 3, "usb_hs": 1, "usb_fs": 2, "waiting": 0}

# Regions in standby coordinates (x, y, w, h) that animate or carry the countdown.
DOT = (142, 306, 28, 28)
BOTTOM_LINE = (28, 432, 1864, 2)
COUNTDOWN = (190 + 29 * 24, 300, 400, 40)  # after "NEW FIRMWARE - CONFIRM WITHIN "


class Renderer:
    def __init__(self, tmp: Path) -> None:
        cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        self.exe = tmp / "standby_preview"
        self.tmp = tmp
        subprocess.run([cc, "-std=c11", "-O2", f"-I{FW / 'include'}", str(FW / "tests" / "standby_preview.c"),
                        str(FW / "src" / "standby.c"), "-o", str(self.exe)], check=True)

    def page(self, state: int, countdown: int, hz: int) -> np.ndarray:
        out = self.tmp / "page.raw"
        subprocess.run([str(self.exe), "page", str(state), str(countdown), str(hz), str(out)], check=True)
        return np.fromfile(out, dtype="<u2").reshape(H, W)


def scanout(dev: OpenTrofeoDevice) -> tuple[np.ndarray, int]:
    addr = struct.unpack("<I", dev.read_memory(TFT_ADDR_REG, 4))[0]
    if addr not in FB_ADDRS:
        raise RuntimeError(f"scanout address 0x{addr:08X} is not a framebuffer")
    raw = np.frombuffer(dev.read_framebuffer(addr), dtype="<u2").reshape(W, STRIDE)
    # standby (x, y) is stored at buffer row 1919 - x, column y
    return raw[::-1, :H].T.copy(), addr


def mask(*regions) -> np.ndarray:
    m = np.ones((H, W), bool)
    for x, y, w, h in regions:
        m[y:y + h, x:x + w] = False
    return m


def compare(got: np.ndarray, want: np.ndarray, m: np.ndarray) -> int:
    return int(np.count_nonzero((got != want) & m))


def wait_present(timeout: float, gone_first: bool) -> None:
    start = time.monotonic()
    while gone_first and OPEN_ID in {(v, p) for v, p, _ in list_usb_devices()}:
        if time.monotonic() - start > timeout:
            raise RuntimeError("device did not reboot")
        time.sleep(0.1)
    while OPEN_ID not in {(v, p) for v, p, _ in list_usb_devices()}:
        if time.monotonic() - start > timeout:
            raise RuntimeError("device did not come back")
        time.sleep(0.1)
    time.sleep(1.0)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("image", type=Path)
    ap.add_argument("--output", type=Path)
    ap.add_argument("--skip-install", action="store_true", help="image already installed and confirmed")
    args = ap.parse_args()
    result: dict = {"checks": {}, "passed": False}
    with tempfile.TemporaryDirectory() as tmp:
        render = Renderer(Path(tmp))
        try:
            if not args.skip_install:
                with OpenTrofeoDevice() as dev:
                    dev.self_ota(args.image.read_bytes())
                wait_present(40.0, gone_first=True)
                with OpenTrofeoDevice() as dev:
                    info, cfg = dev.get_info(), dev.get_config()
                    result["firmware"] = info.fw_ver
                    hz = cfg.refresh_hz
                    got, addr = scanout(dev)
                    want = render.page(STATES["confirm"], 60, hz)
                    diff = compare(got, want, mask(DOT, BOTTOM_LINE, COUNTDOWN))
                    shown = None
                    for n in range(60, 40, -1):  # which countdown value is on screen
                        cand = render.page(STATES["confirm"], n, hz)
                        if compare(got, cand, mask(DOT, BOTTOM_LINE)) == 0:
                            shown = n
                            break
                    result["checks"]["confirm_page"] = {"diff_pixels": diff, "countdown_shown": shown,
                                                        "scanout": f"0x{addr:08X}", "pass": diff == 0 and shown is not None}
                    print(f"1 confirm page: diff {diff}, countdown {shown}", flush=True)
                    dev.confirm_boot()
            with OpenTrofeoDevice() as dev:
                info, cfg = dev.get_info(), dev.get_config()
                result["firmware"] = info.fw_ver
                hz = cfg.refresh_hz
                time.sleep(0.5)
                want = render.page(STATES["usb_hs"], 0, hz)
                m = mask(DOT, BOTTOM_LINE)
                got, addr = scanout(dev)
                diff = compare(got, want, m)
                result["checks"]["connected_page"] = {"diff_pixels": diff, "pass": diff == 0}
                print(f"2 connected page: diff {diff}", flush=True)

                colors = set()
                for _ in range(6):
                    got, _ = scanout(dev)
                    x, y, w, h = DOT
                    colors.add(int(got[y + h // 2, x + w // 2]))
                    time.sleep(0.4)
                result["checks"]["dot_breathing"] = {"distinct_colors": len(colors), "pass": len(colors) > 1}
                print(f"3 dot colours seen: {len(colors)}", flush=True)

                frame = np.full(STRIDE * W, 0xF800, dtype="<u2").tobytes()
                dev.send_raw_frame(frame, wait_vsync=True)
                got, _ = scanout(dev)
                host_frame = bool((got == 0xF800).mean() > 0.99)
                time.sleep(cfg.idle_timeout_ms / 1000 + 1.5)
                got, _ = scanout(dev)
                diff = compare(got, want, m)
                result["checks"]["return_to_standby"] = {"host_frame_shown": host_frame, "diff_pixels": diff,
                                                         "pass": host_frame and diff == 0}
                print(f"4 host frame shown {host_frame}, back to standby: diff {diff}", flush=True)

                dev.fill_display(0x07E0, wait_vsync=True)
                time.sleep(cfg.idle_timeout_ms / 1000 + 1.5)
                got, _ = scanout(dev)
                held = bool((got == 0x07E0).mean() > 0.99)
                result["checks"]["fill_holds_while_connected"] = {"pass": held}
                print(f"5 FILL still shown after the timeout while connected: {held}", flush=True)
                dev.set_config(CONFIG_KEY_IDLE_TIMEOUT_MS, 200, persist=False)
                caps = dev.get_info().capabilities
                result["checks"]["capability_api_v1"] = {"capabilities": f"0x{caps:08X}",
                                                         "pass": bool(caps & CAP_API_V1)}
                print(f"9 capabilities 0x{caps:08X}", flush=True)

            raw, _ = claim_trofeo_usb(*OPEN_ID)
            try:
                before = request_usb_diag(raw, reattach=True)
            finally:
                usb.util.dispose_resources(raw)
            wait_present(20.0, gone_first=True)
            time.sleep(1.0)
            raw, _ = claim_trofeo_usb(*OPEN_ID)
            try:
                after = request_usb_diag(raw)
            finally:
                usb.util.dispose_resources(raw)
            ok = before.in_limit == 64 and after.in_limit == 512
            result["checks"]["in_limit_reset"] = {"before": before.in_limit, "after": after.in_limit, "pass": ok}
            print(f"7 IN limit {before.in_limit} -> {after.in_limit} after re-attach", flush=True)

            with OpenTrofeoDevice() as dev:
                got, _ = scanout(dev)
                diff = compare(got, want, m)
                result["checks"]["fill_returns_after_disconnect"] = {"diff_pixels": diff, "pass": diff == 0}
                print(f"6 after the host left: back to standby diff {diff}", flush=True)
                dev.set_config(CONFIG_KEY_IDLE_TIMEOUT_MS, cfg.idle_timeout_ms, persist=False)

                dev.bench_bulk(size_bytes=512 * 1024, frames=1)
                time.sleep(6.5)
                got, _ = scanout(dev)
                diff = compare(got, want, m)
                result["checks"]["bench_returns_to_standby"] = {"diff_pixels": diff, "pass": diff == 0}
                print(f"8 after a Bulk benchmark: back to standby diff {diff}", flush=True)
            result["passed"] = all(c["pass"] for c in result["checks"].values())
        except Exception as exc:  # noqa: BLE001
            result["error"] = f"{type(exc).__name__}: {exc}"
            print(f"ERROR: {result['error']}", flush=True)
        finally:
            if args.output:
                args.output.write_text(json.dumps(result, indent=2) + "\n")
    print("Standby page check:", "PASS" if result["passed"] else "FAIL")
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
