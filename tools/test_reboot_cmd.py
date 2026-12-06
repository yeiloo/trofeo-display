#!/usr/bin/env python3
"""Reboot into each refresh rate and talk to the device immediately (TDOF-DISP-0.11+).

Investigates the Windows V0.11 retest failure: right after a REBOOT into 60 Hz the first
command only wrote 64 of 512 bytes and Bulk OUT then timed out until a replug. Each cycle:

  1. set the refresh rate (persisted) and REBOOT,
  2. as soon as the device enumerates, send GET_CONFIG, a volatile SET_CONFIG and PING,
  3. read a 512-byte STATS header (64-byte IN packets, the library default).

Marks per cycle: '.' all good, 'r' the host library had to re-attach the device over EP0
when opening it (0.14+), 'F' a command failed but the device answered again within
--recover-timeout s without a replug, 'X' it did not (power-cycle, the run stops).
The image must already be confirmed (REBOOT is refused otherwise). Restores 48 Hz.

  PYTHONPATH=host python tools/test_reboot_cmd.py [--cycles 10] [--rates 48,55,60] [--output result.json]
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import time

from trofeo.ly_protocol import list_usb_devices
from trofeo.open_protocol import CONFIG_KEY_IDLE_TIMEOUT_MS, OpenTrofeoDevice

OPEN_ID = (0x0416, 0x540F)


def present() -> bool:
    return OPEN_ID in {(v, p) for v, p, _ in list_usb_devices()}


def wait_present(timeout_s: float, *, gone_first: bool) -> float:
    start = time.monotonic()
    if gone_first:
        while present():
            if time.monotonic() - start > timeout_s:
                raise RuntimeError("device never disconnected after REBOOT")
            time.sleep(0.05)
    while not present():
        if time.monotonic() - start > timeout_s:
            raise RuntimeError("device did not enumerate")
        time.sleep(0.05)
    return time.monotonic() - start


def first_contact(hz: int) -> int:
    with OpenTrofeoDevice(timeout_ms=2000) as dev:
        cfg = dev.get_config()
        if cfg.refresh_hz != hz:
            raise RuntimeError(f"booted at {cfg.refresh_hz} Hz, expected {hz}")
        dev.set_config(CONFIG_KEY_IDLE_TIMEOUT_MS, cfg.idle_timeout_ms, persist=False)
        dev.ping()
        dev.get_stats()
        return getattr(dev, "usb_recoveries", 0)


def recovered(timeout_s: float) -> bool:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        try:
            with OpenTrofeoDevice(timeout_ms=1500) as dev:
                dev.ping()
                return True
        except Exception:  # noqa: BLE001
            time.sleep(0.5)
    return False


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--cycles", type=int, default=10, help="reboots per refresh rate")
    ap.add_argument("--rates", default="48,55,60")
    ap.add_argument("--recover-timeout", type=float, default=15.0)
    ap.add_argument("--output", type=Path)
    args = ap.parse_args()

    with OpenTrofeoDevice() as dev:
        info = dev.get_info()
        if not dev.get_config().boot_confirmed:
            dev.confirm_boot()
    result: dict = {"firmware": info.fw_ver, "cycles": args.cycles, "marks": {}, "errors": [],
                    "enumerate_s": {}, "completed": False}
    print(f"Firmware {info.fw_ver}", flush=True)
    try:
        for hz in (int(r) for r in args.rates.split(",")):
            marks = ""
            times = []
            for k in range(args.cycles):
                with OpenTrofeoDevice() as dev:
                    dev.set_refresh_rate(hz)
                    dev.reboot()
                times.append(round(wait_present(25.0, gone_first=True), 2))
                try:
                    marks += "r" if first_contact(hz) else "."
                except Exception as exc:  # noqa: BLE001
                    result["errors"].append({"hz": hz, "cycle": k, "error": f"{type(exc).__name__}: {exc}"})
                    if recovered(args.recover_timeout):
                        marks += "F"
                    else:
                        marks += "X"
                        result["marks"][hz] = marks
                        raise RuntimeError(f"wedged at {hz} Hz cycle {k}: {exc}") from exc
                # A trusted image confirms itself after 3 s (15 s before 1.1); until then a reboot
                # would count as a failed boot, so confirm explicitly before the next one.
                with OpenTrofeoDevice() as dev:
                    dev.confirm_boot()
            result["marks"][hz] = marks
            result["enumerate_s"][hz] = times
            print(f"{hz} Hz  {marks}   enumerate {min(times):.1f}-{max(times):.1f} s", flush=True)
        result["completed"] = True
    except RuntimeError as exc:
        result["stopped"] = str(exc)
        print(f"STOPPED: {exc}. Power-cycle the screen if it no longer answers.", flush=True)
    finally:
        try:
            with OpenTrofeoDevice() as dev:
                if dev.get_config().configured_refresh_mode != 0:
                    dev.set_refresh_rate(48)
                    result["note"] = "48 Hz saved; it applies at the next boot"
        except Exception:  # noqa: BLE001
            pass
        if args.output:
            args.output.write_text(json.dumps(result, indent=2) + "\n")
    print("Reboot/first-command check:", "COMPLETE" if result["completed"] else "STOPPED")
    return 0 if result["completed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
