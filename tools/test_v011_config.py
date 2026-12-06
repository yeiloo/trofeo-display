#!/usr/bin/env python3
"""V0.11 hardware check: persistent settings, runtime refresh rate, REBOOT and auto-confirm.

Runs unattended against a screen on USB. It installs the given image with SELF_OTA
(or stock LY OTA), confirms the first boot, then checks:

  1. INFO reports TDOF-DISP-0.11 or newer with the CONFIG capability.
  2. Settings survive REBOOT (boot brightness, idle timeout).
  3. The image becomes trusted and auto-confirms itself without a host command.
  4. Each refresh profile measures within 1 Hz of nominal through STATS VSYNC counts.
  5. A JPEG round trip still reads back (luma error <= 2) at every refresh rate.
  6. Settings are restored to stock defaults (48 Hz, 70 %, 5000 ms) at the end.

Usage:
  PYTHONPATH=host:tools python tools/test_v011_config.py firmware/build/trofeo_fw.bin [--output result.json]
"""

from __future__ import annotations

import argparse
from hashlib import sha256
import json
import re
from pathlib import Path
import time

from trofeo.ly_protocol import LyDevice, list_usb_devices
from trofeo.open_protocol import (
    CAP_CONFIG, CONFIG_KEY_BOOT_BRIGHTNESS, CONFIG_KEY_IDLE_TIMEOUT_MS, OpenTrofeoDevice,
)
from trofeo.ota import flash_ota

OPEN_ID = (0x0416, 0x540F)
STOCK_ID = (0x0416, 0x5408)
AUTO_CONFIRM_S = 15  # 0.11-1.0; 1.1 confirms after 3 s, waiting longer is harmless


def usb_ids() -> set[tuple[int, int]]:
    return {(v, p) for v, p, _ in list_usb_devices()}


def wait_for(ident: tuple[int, int], timeout_s: float = 20.0, *, gone_first: bool = False) -> None:
    deadline = time.monotonic() + timeout_s
    if gone_first:
        while ident in usb_ids():
            if time.monotonic() > deadline:
                raise RuntimeError(f"{ident} never disconnected")
            time.sleep(0.2)
    while ident not in usb_ids():
        if time.monotonic() > deadline:
            raise RuntimeError(f"{ident} did not enumerate within {timeout_s} s (ids={usb_ids()})")
        time.sleep(0.3)
    time.sleep(0.5)


def install(image: Path) -> None:
    ids = usb_ids()
    if OPEN_ID in ids:
        with OpenTrofeoDevice() as dev:
            dev.self_ota(image.read_bytes())
    elif STOCK_ID in ids:
        with LyDevice() as dev:
            assert dev.get_device_info().checksum_ok
            flash_ota(dev, image.read_bytes())
    else:
        raise RuntimeError(f"No Trofeo USB device found: {ids}")
    wait_for(OPEN_ID, 30.0, gone_first=OPEN_ID in ids)


def reboot() -> None:
    with OpenTrofeoDevice() as dev:
        dev.reboot()
    wait_for(OPEN_ID, 20.0, gone_first=True)


def measure_vsync_hz(dev: OpenTrofeoDevice, seconds: float = 2.0) -> float:
    a = dev.get_stats()
    time.sleep(seconds)
    b = dev.get_stats()
    return (b["vsyncs"] - a["vsyncs"]) * b["clock_hz"] / ((b["ticks"] - a["ticks"]) & 0xFFFFFFFF)


def jpeg_roundtrip(dev: OpenTrofeoDevice) -> dict:
    """Decode a native JPEG on the device and compare the framebuffer with the source."""
    from io import BytesIO

    import numpy as np
    from PIL import Image

    from trofeo.framebuffer import compare_framebuffer

    width = dev.get_info().framebuffer_width
    x = np.linspace(0, 255, width, dtype=np.uint8)
    y = np.linspace(0, 255, 1920, dtype=np.uint8)[:, None]
    rgb = np.stack([np.broadcast_to(x, (1920, width)), np.broadcast_to(y, (1920, width)),
                    np.full((1920, width), 96, np.uint8)], axis=2)
    buf = BytesIO()
    Image.fromarray(rgb, "RGB").save(buf, "JPEG", quality=85, subsampling=2)
    jpeg = buf.getvalue()
    reply = dev.send_jpeg_frame(jpeg, vsync=True, hold=True)
    time.sleep(0.1)
    report = compare_framebuffer(dev.read_framebuffer(reply.val3), jpeg, width=width, height=1920, jpeg=True)
    assert report.max_luma_error is not None and report.max_luma_error <= 2, report
    return report._asdict()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("image", type=Path, help="raw firmware .bin (not .ota.bin)")
    ap.add_argument("--output", type=Path, help="write the result JSON here")
    ap.add_argument("--skip-install", action="store_true", help="test the firmware already on the device")
    args = ap.parse_args()

    result: dict = {"image": str(args.image), "sha256": sha256(args.image.read_bytes()).hexdigest()}
    if not args.skip_install:
        print(f"Installing {args.image} ...", flush=True)
        install(args.image)

    with OpenTrofeoDevice(timeout_ms=3000) as dev:
        info = dev.get_info()
        m = re.fullmatch(r"TDOF-DISP-(\d+)\.(\d+)", info.fw_ver)
        assert m and (int(m[1]), int(m[2])) >= (0, 11), info.fw_ver
        assert info.capabilities & CAP_CONFIG, hex(info.capabilities)
        cfg = dev.get_config()
        result["fresh_boot"] = cfg.__dict__.copy()
        if not args.skip_install:
            assert not cfg.boot_trusted, "a freshly installed image must start untrusted"
        dev.confirm_boot()
        assert dev.get_config().boot_confirmed

    # 2. Persistence across REBOOT
    with OpenTrofeoDevice() as dev:
        dev.set_config(CONFIG_KEY_BOOT_BRIGHTNESS, 55)
        dev.set_config(CONFIG_KEY_IDLE_TIMEOUT_MS, 12345)
    print("Rebooting to check persistence ...", flush=True)
    reboot()
    with OpenTrofeoDevice() as dev:
        cfg = dev.get_config()
        assert cfg.boot_trusted, "image should be trusted after one confirmed boot"
        assert cfg.boot_brightness == 55 and cfg.brightness == 55, cfg
        assert cfg.idle_timeout_ms == 12345, cfg
        assert not cfg.boot_confirmed
        result["persisted"] = True

    # 3. Auto-confirm without any host command
    print(f"Waiting {AUTO_CONFIRM_S + 2} s for auto-confirm ...", flush=True)
    time.sleep(AUTO_CONFIRM_S + 2)
    with OpenTrofeoDevice() as dev:
        assert dev.get_config().boot_confirmed, "trusted image did not auto-confirm"
    result["auto_confirm"] = True

    # 4/5. Each refresh profile
    result["refresh"] = {}
    for hz in (55, 60, 48):
        with OpenTrofeoDevice() as dev:
            assert dev.set_refresh_rate(hz) or dev.get_config().refresh_hz == hz
        print(f"Rebooting into {hz} Hz ...", flush=True)
        reboot()
        with OpenTrofeoDevice() as dev:
            cfg = dev.get_config()
            measured = measure_vsync_hz(dev)
            check = jpeg_roundtrip(dev)
        print(f"  {hz} Hz profile: active {cfg.refresh_hz} Hz, measured {measured:.2f} Hz", flush=True)
        assert cfg.refresh_hz == hz, cfg
        assert abs(measured - {48: 48.04, 55: 54.90, 60: 59.99}[hz]) < 1.0, measured
        result["refresh"][hz] = {"measured_hz": round(measured, 2), "readback": check}

    # 6. Restore stock defaults
    with OpenTrofeoDevice() as dev:
        dev.set_config(CONFIG_KEY_BOOT_BRIGHTNESS, 70)
        dev.set_config(CONFIG_KEY_IDLE_TIMEOUT_MS, 5000)
        cfg = dev.get_config()
        assert cfg.refresh_hz == 48 and cfg.boot_brightness == 70 and cfg.idle_timeout_ms == 5000
    result["restored_defaults"] = True

    text = json.dumps(result, indent=2, default=str)
    print(text)
    if args.output:
        args.output.write_text(text + "\n")
    print("V0.11 config check: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
