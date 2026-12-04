#!/usr/bin/env python3
"""Measure the four Phase 2 sources using the same frames on each firmware."""

from __future__ import annotations

import argparse
from hashlib import sha256
import json
from pathlib import Path
from statistics import mean, median, quantiles
import time

from PIL import __version__ as pillow_version, features
from bench_assets.generate import SCENES, frame_sequence

from trofeo.open_protocol import CAP_READ_MEM, CAP_STATS, OpenTrofeoDevice


def percentiles_us(ns: list[int]) -> dict[str, float]:
    p95 = quantiles(ns, n=20, method="inclusive")[18] if len(ns) > 1 else ns[0]
    return {"p50": round(median(ns) / 1e3, 1), "p95": round(p95 / 1e3, 1)}


def wait_for_jpeg(dev: OpenTrofeoDevice, wanted: int) -> None:
    deadline = time.monotonic() + 0.5
    while dev.ping().val3 != wanted:
        if time.monotonic() >= deadline:
            raise RuntimeError("JPEG scanout count did not reach the submitted frame count")
        time.sleep(0.002)


def measure(dev: OpenTrofeoDevice, frames: list[bytes], count: int, jpeg: bool, vsync: bool) -> dict:
    def send(index: int):
        frame = frames[index % len(frames)]
        if jpeg:
            return dev.send_jpeg_frame(frame, vsync=vsync, hold=True)
        return dev.send_raw_frame(frame, wait_vsync=vsync, hold=True)

    for index in range(4):
        send(index)
    if jpeg and vsync:
        time.sleep(0.03)
    info = dev.get_info()
    timed = bool(info.capabilities & CAP_STATS)
    if timed:
        dev.get_stats(reset=True)
    before = dev.ping()
    durations = []
    start = time.perf_counter_ns()
    for index in range(count):
        sent_at = time.perf_counter_ns()
        reply = send(index)
        durations.append(time.perf_counter_ns() - sent_at)
    if jpeg:
        wait_for_jpeg(dev, (before.val3 + count) & 0xffffffff)
    elapsed = time.perf_counter_ns() - start
    after = dev.ping()
    accepted = (after.val2 - before.val2) & 0xffffffff
    if accepted != count:
        raise RuntimeError(f"Firmware counted {accepted} frames, expected {count}")
    device = dev.get_stats() if timed else None
    readback = None
    if info.capabilities & CAP_READ_MEM:
        from trofeo.framebuffer import compare_framebuffer

        report = compare_framebuffer(
            dev.read_framebuffer(reply.val3), frames[(count - 1) % len(frames)],
            width=info.framebuffer_width, height=1920, jpeg=jpeg,
        )
        readback = report._asdict()
    return {
        "frames": count, "vsync": vsync, "fps": round(count * 1e9 / elapsed, 2),
        "jpeg_scanout_swaps": (after.val3 - before.val3) & 0xffffffff if jpeg else None,
        "average_payload_bytes": round(mean(len(frames[i % len(frames)]) for i in range(count)), 1),
        "average_wire_payload_bytes": round(mean((len(frames[i % len(frames)]) + 511) & ~511
                                                 for i in range(count)), 1),
        "transaction_us": percentiles_us(durations), "device": device, "readback": readback,
        "sequence_sha256": sha256(b"".join(frames)).hexdigest(),
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--frames", type=int, default=120)
    parser.add_argument("--mode", choices=("all", "jpeg", "rgb565"), default="all")
    parser.add_argument("--scene", choices=SCENES, action="append")
    parser.add_argument("--immediate", action="store_true", help="Present without waiting for VSYNC")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--asset-dir", type=Path, default=Path(__file__).parent / "bench_assets" / "build")
    args = parser.parse_args()
    if args.frames < 1:
        parser.error("--frames must be positive")
    modes = ("jpeg", "rgb565") if args.mode == "all" else (args.mode,)
    results = []
    with OpenTrofeoDevice(timeout_ms=2000) as dev:
        info = dev.get_info()
        for mode in modes:
            for scene in args.scene or SCENES:
                frames = frame_sequence(scene, args.asset_dir, jpeg=mode == "jpeg",
                                        stride=info.framebuffer_width)
                entry = measure(dev, frames, args.frames, mode == "jpeg", not args.immediate)
                entry.update(scene=scene, format=mode)
                results.append(entry)
                print(f"{mode:6} {scene:10} {entry['fps']:6.2f} FPS", flush=True)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps({
        "firmware": info.fw_ver, "confirmed": info.boot_confirmed, "stride": info.framebuffer_width,
        "pillow": pillow_version, "libjpeg_turbo": features.version_feature("libjpeg_turbo"),
        "samples": results,
    }, allow_nan=False, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
