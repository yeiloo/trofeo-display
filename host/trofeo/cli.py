"""Unified CLI for Trofeo Vision 9.16" USB display (Windows & macOS)."""

from __future__ import annotations

import argparse
import math
from pathlib import Path
import sys

from . import __version__
from .ly_protocol import LyDevice, claim_trofeo_usb, list_usb_devices
from .open_protocol import OPEN_PID, OPEN_VID, OpenTrofeoDevice, request_usb_diag
from .ota import flash_ota, pack_ota_image
from .stream import run_fps_test, run_pattern_test, run_screen_mirror


def cmd_list(_args: argparse.Namespace) -> int:
    devices = list_usb_devices()
    found = False
    for vid, pid, note in devices:
        suffix = f"  <-- {note}" if note else ""
        if note:
            found = True
        print(f"  {vid:04X}:{pid:04X}{suffix}")
    if not found:
        print("  (No Trofeo device detected: expected 0416:5408 or 0416:540F)")
    return 0


def cmd_probe(_args: argparse.Namespace) -> int:
    with LyDevice() as dev:
        info = dev.get_device_info()
    print(f"DeviceID   : {info.device_id_hex}")
    print(f"lcd_type   : 0x{info.lcd_type:08X}  (PM={info.pm}, SUB={info.sub})")
    print(f"Resolution : {info.width} x {info.height}  (xy_offset={info.xy_offset})")
    print(f"Backlight  : {info.backlight}% (hardware PWM7)")
    print(f"Logo       : id={info.logo_id}, angle={info.logo_angle}")
    print(f"Checksum   : 0x{info.checksum:08X} ({'OK' if info.checksum_ok else 'MISMATCH'})")
    return 0


def cmd_brightness(args: argparse.Namespace) -> int:
    with LyDevice() as dev:
        dev.set_brightness(args.duty)
    print(f"Hardware PWM7 backlight set to {args.duty}%")
    return 0


def cmd_ota_status(_args: argparse.Namespace) -> int:
    with LyDevice() as dev:
        pct = dev.get_ota_progress()
    print(f"OTA progress: {pct}%")
    return 0


def cmd_push_jpeg(args: argparse.Namespace) -> int:
    jpeg_bytes = args.image.read_bytes()
    with LyDevice() as dev:
        dev.send_jpeg(jpeg_bytes)
    print(f"Sent JPEG frame ({len(jpeg_bytes)} bytes) OK")
    return 0


def cmd_ota(args: argparse.Namespace) -> int:
    if args.firmware.name.lower().endswith(".ota.bin"):
        raise ValueError("Use the raw firmware .bin; this command adds the LY checksum")
    raw_fw = args.firmware.read_bytes()
    _, info = pack_ota_image(raw_fw)

    print("=== Trofeo USB OTA Flash ===")
    print(f"File       : {args.firmware}")
    print(f"Raw size   : {info.raw_size} bytes")
    print(f"OTA size   : {info.ota_size} bytes")
    print(f"Checksum   : 0x{info.checksum_be32:08X} (BE32 byte sum)")
    print(f"SHA-256    : {info.sha256_raw}")
    print(f"ARM vector : {'OK' if info.looks_like_arm_vector_table else 'UNEXPECTED'}")
    print("Target slot: AppPart1 (0x0B2000), flag sector 0x1BF000 (App0 0x010200 untouched)")

    if not info.looks_like_arm_vector_table and not args.allow_non_arm:
        print(
            "[ERROR] Firmware does not start with a valid ARM vector instruction. "
            "Pass --allow-non-arm to override.",
            file=sys.stderr,
        )
        return 2

    if not args.yes:
        ans = input("Type 'YES' to flash AppPart1 via USB OTA: ").strip()
        if ans != "YES":
            print("Aborted.")
            return 1

    with LyDevice() as dev:
        dev_info = dev.get_device_info()
        if not dev_info.checksum_ok:
            raise RuntimeError("Stock device info checksum mismatch. Check the device before flashing.")
        print(
            f"[1/3] Connected: DeviceID={dev_info.device_id_hex}, "
            f"PM={dev_info.pm}, SUB={dev_info.sub}, Backlight={dev_info.backlight}%"
        )

        last_printed = -1

        def on_upload(sent: int, total: int) -> None:
            nonlocal last_printed
            pct = (sent * 100) // total
            if pct >= last_printed + 10 or sent == total:
                last_printed = pct
                print(f"[2/3] Uploading USB Bulk OTA... {pct:3d}% ({sent}/{total} B)")

        def on_flash(pct: int) -> None:
            print(f"[3/3] Device flashing AppPart1... {pct:3d}%")

        history = flash_ota(
            dev,
            raw_fw,
            poll_timeout_s=args.timeout,
            on_upload_progress=on_upload,
            on_flash_progress=on_flash,
        )

    if history[-1] == 100:
        print(f"Device reported 100% (progress: {history}). Run 'trofeo list' after it restarts.")
    else:
        print(f"USB disconnected during finalization (progress: {history}). Check the next boot with 'trofeo list'.")
    return 0


def cmd_open_info(_args: argparse.Namespace) -> int:
    with OpenTrofeoDevice() as dev:
        info = dev.get_info()
        speed = dev.usb_speed
    print(f"Firmware   : {info.fw_ver}")
    print(f"USB Speed  : {speed or 'unknown'}")
    print(f"Resolution : {info.width} x {info.height}")
    print(f"Backlight  : {info.brightness}% (hardware PWM7)")
    print(f"Target FPS : {info.target_fps}")
    print(f"Boot State : seq={info.boot_seq}, confirmed={info.boot_confirmed}")
    print(f"Max FB DMA : {info.max_fb_bytes} bytes")
    if info.supports_jpeg:
        print("JPEG       : hardware baseline decode")
    return 0


def cmd_open_brightness(args: argparse.Namespace) -> int:
    with OpenTrofeoDevice() as dev:
        dev.set_brightness(args.duty)
    print(f"[OpenFW] Hardware PWM7 backlight set to {args.duty}% (volatile, zero flash wear)")
    return 0


def cmd_open_stats(args: argparse.Namespace) -> int:
    with OpenTrofeoDevice() as dev:
        stats = dev.get_stats(reset=args.reset, include_trace=args.trace)
    import json

    print(json.dumps(stats, indent=2))
    return 0


def cmd_open_idle_timeout(args: argparse.Namespace) -> int:
    with OpenTrofeoDevice() as dev:
        rep = dev.set_idle_timeout(args.ms)
    if args.ms == 0:
        print("[OpenFW] Stream idle standby disabled (last frame stays on screen)")
    else:
        print(f"[OpenFW] Stream idle standby timeout set to {rep.val2 or args.ms} ms")
    return 0


def cmd_open_bench(args: argparse.Namespace) -> int:
    with OpenTrofeoDevice() as dev:
        mb_s = dev.bench_bulk(size_bytes=args.size, frames=args.frames, verify_sum=args.verify)
    fps = (mb_s * 1024 * 1024) / args.size
    print(f"[OpenFW] Bulk DMA throughput: {mb_s:.2f} MiB/s ({fps:.1f} raw frames/s @ {args.size} B, verify={args.verify})")
    return 0


def cmd_open_reboot_stock(_args: argparse.Namespace) -> int:
    with OpenTrofeoDevice() as dev:
        dev.reboot_to_stock()
    print("[OpenFW] Switched to Stock App0 (0416:5408). Device rebooting...")
    return 0


def cmd_open_usb_diag(args: argparse.Namespace) -> int:
    """Read the EP0 USB diagnostic block without touching Bulk endpoints (0.14+)."""
    import json
    import usb.util

    dev, _ = claim_trofeo_usb(OPEN_VID, OPEN_PID)
    try:
        diag = request_usb_diag(dev, reattach=args.reattach or args.variant is not None,
                                variant=args.variant)
    finally:
        usb.util.dispose_resources(dev)
    print(json.dumps(diag.as_dict(), indent=2))
    if args.reattach or args.variant is not None:
        print("[OpenFW] Device is re-attaching; it re-enumerates in about 1-2 s.")
    return 0


def cmd_open_config(args: argparse.Namespace) -> int:
    from .open_protocol import (
        CAP_CONFIG, CONFIG_KEY_BOOT_BRIGHTNESS, CONFIG_KEY_IDLE_TIMEOUT_MS, REFRESH_MODES,
    )

    persist = not args.volatile
    with OpenTrofeoDevice() as dev:
        if not dev.get_info().capabilities & CAP_CONFIG:
            raise RuntimeError("This firmware has no runtime settings; update to TDOF-DISP-0.11 or newer")
        reboot = False
        if args.refresh is not None:
            reboot |= dev.set_refresh_rate(args.refresh, persist=persist)
        if args.brightness is not None:
            dev.set_config(CONFIG_KEY_BOOT_BRIGHTNESS, args.brightness, persist=persist)
        if args.idle_timeout is not None:
            dev.set_config(CONFIG_KEY_IDLE_TIMEOUT_MS, args.idle_timeout, persist=persist)
        if reboot and args.reboot:
            dev.reboot()
            print("[OpenFW] Rebooting to apply the refresh rate...")
            return 0
        cfg = dev.get_config()
    hz_by_mode = {mode: hz for hz, mode in REFRESH_MODES.items()}
    print(f"Refresh    : {cfg.refresh_hz} Hz active, "
          f"{hz_by_mode.get(cfg.configured_refresh_mode, '?')} Hz configured")
    print(f"Backlight  : {cfg.brightness}% now, {cfg.boot_brightness}% at boot")
    print(f"Idle       : {cfg.idle_timeout_ms} ms")
    print(f"Boot       : confirmed={cfg.boot_confirmed}, trusted={cfg.boot_trusted}, "
          f"settings_reset_by_rescue={cfg.soft_rescued}")
    if reboot:
        print("[OpenFW] The new refresh rate applies after a reboot (add --reboot).")
    return 0


def cmd_open_reboot(_args: argparse.Namespace) -> int:
    with OpenTrofeoDevice() as dev:
        dev.reboot()
    print("[OpenFW] Rebooting Open Firmware...")
    return 0


def cmd_open_confirm(_args: argparse.Namespace) -> int:
    with OpenTrofeoDevice() as dev:
        dev.confirm_boot()
    print("[OpenFW] Current App1 boot confirmed.")
    return 0


def cmd_open_ota(args: argparse.Namespace) -> int:
    if args.firmware.name.lower().endswith(".ota.bin"):
        raise ValueError("Use the raw firmware .bin for Open Firmware self-update")
    raw_fw = args.firmware.read_bytes()
    _, info = pack_ota_image(raw_fw)
    if not info.looks_like_arm_vector_table:
        raise ValueError("Firmware does not start with a valid ARM vector instruction")
    with OpenTrofeoDevice() as dev:
        dev.self_ota(raw_fw)
    print(f"[OpenFW] Self-OTA ({len(raw_fw)} B) succeeded! Device rebooting into new App1...")
    return 0


def cmd_open_fps(args: argparse.Namespace) -> int:
    with OpenTrofeoDevice() as dev:
        if args.confirm:
            dev.confirm_boot()
        fps, mb_s = run_fps_test(
            dev,
            frames=args.frames,
            brightness=args.brightness,
            wait_vsync=args.vsync,
        )
    print(f"[OpenFW] Display FPS test ({args.frames} RGB565 frames): {fps:.2f} FPS ({mb_s:.2f} MiB/s)")
    return 0


def rgb565_color(value: str) -> int:
    value = value.removeprefix("#")
    if len(value) != 6 or any(c not in "0123456789abcdefABCDEF" for c in value):
        raise argparse.ArgumentTypeError("Expected a six-digit RGB color, e.g. FF0000")
    rgb = int(value, 16)
    return ((rgb >> 8) & 0xF800) | ((rgb >> 5) & 0x07E0) | ((rgb >> 3) & 0x001F)


def cmd_open_pattern(args: argparse.Namespace) -> int:
    if not math.isfinite(args.duration) or args.duration < 0:
        raise ValueError("--duration must be finite and nonnegative")
    if not math.isfinite(args.fps) or not 0 < args.fps <= 30:
        raise ValueError("--fps must be greater than 0 and at most 30")
    if args.color is not None and args.duration:
        raise ValueError("--color is for a static frame")
    with OpenTrofeoDevice() as dev:
        if args.brightness is not None:
            dev.set_brightness(args.brightness)
        if args.color is not None:
            dev.fill_display(args.color, wait_vsync=args.vsync)
            print(f"[OpenFW] Displaying solid RGB565 color 0x{args.color:04X}")
        elif args.duration:
            frames, fps = run_pattern_test(dev, fps=args.fps, duration_s=args.duration,
                                           wait_vsync=args.vsync)
            print(f"[OpenFW] Motion test: {frames} frames, avg {fps:.2f} FPS")
        else:
            dev.draw_test_pattern(wait_vsync=args.vsync)
            print("[OpenFW] Displaying the static firmware calibration pattern")
    return 0


def cmd_open_mirror(args: argparse.Namespace) -> int:
    with OpenTrofeoDevice() as dev:
        if args.confirm:
            dev.confirm_boot()
        print(
            f"[OpenFW] Mirroring host region ({args.x},{args.y} {args.width}x{args.height}) "
            f"-> display (target {args.fps} FPS, offset_x={args.offset_x}, rotate={args.rotate})..."
        )
        sent, avg_fps = run_screen_mirror(
            dev,
            x=args.x,
            y=args.y,
            width=args.width,
            height=args.height,
            fps=args.fps,
            brightness=args.brightness,
            duration_s=args.duration,
            active_x_offset=args.offset_x,
            active_w=args.active_w,
            rotate=args.rotate,
            wait_vsync=args.vsync,
            jpeg=args.jpeg,
            jpeg_quality=args.jpeg_quality,
            jpeg_subsampling=args.jpeg_subsampling,
            partial=args.partial,
            capture_backend=args.capture,
            partial_mode=args.partial_mode,
            refine_delay_s=args.refine_delay,
        )
    print(f"[OpenFW] Mirror ended: {sent} frames, avg {avg_fps:.2f} FPS")
    return 0


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        prog="trofeo",
        description="Trofeo Vision 9.16\" cross-platform USB display & OTA CLI",
    )
    ap.add_argument("--version", action="version", version=f"%(prog)s {__version__}")
    sub = ap.add_subparsers(dest="command", required=True)

    p_list = sub.add_parser("list", help="List USB devices")
    p_list.set_defaults(func=cmd_list)

    p_probe = sub.add_parser("probe", help="Read-only LY handshake (DEV_INFO)")
    p_probe.set_defaults(func=cmd_probe)

    p_br = sub.add_parser("brightness", help="Set hardware PWM7 backlight (0..100)")
    p_br.add_argument("duty", type=int, help="Backlight duty cycle (0..100)")
    p_br.set_defaults(func=cmd_brightness)

    p_stat = sub.add_parser("ota-status", help="Query device OTA flashing progress")
    p_stat.set_defaults(func=cmd_ota_status)

    p_jpg = sub.add_parser("push-jpeg", help="Push a single JPEG frame over LY protocol")
    p_jpg.add_argument("image", type=Path, help="Path to JPEG file (<= 512,000 bytes)")
    p_jpg.set_defaults(func=cmd_push_jpeg)

    p_ota = sub.add_parser("ota", help="Flash firmware to AppPart1 via USB LY OTA")
    p_ota.add_argument("firmware", type=Path, help="Path to raw firmware binary (<= 1 MiB)")
    p_ota.add_argument("--yes", action="store_true", help="Skip interactive confirmation")
    p_ota.add_argument(
        "--allow-non-arm",
        action="store_true",
        help="Allow flashing binaries without an ARM vector table header",
    )
    p_ota.add_argument(
        "--timeout",
        type=float,
        default=45.0,
        help="Max seconds to poll device flashing progress (default: 45)",
    )
    p_ota.set_defaults(func=cmd_ota)

    p_oi = sub.add_parser("open-info", help="Query Trofeo Open Firmware info (0416:540F)")
    p_oi.set_defaults(func=cmd_open_info)

    p_ob = sub.add_parser("open-brightness", help="Set volatile PWM7 brightness on Open Firmware")
    p_ob.add_argument("duty", type=int, help="0..100")
    p_ob.set_defaults(func=cmd_open_brightness)

    p_stats = sub.add_parser("open-stats", help="Read firmware phase timings and VSYNC counts as JSON")
    p_stats.add_argument("--reset", action="store_true", help="Clear frame statistics after reading")
    p_stats.add_argument("--trace", action="store_true", help="Include raw tick durations for the last 256 frames")
    p_stats.set_defaults(func=cmd_open_stats)

    p_idle = sub.add_parser(
        "open-idle-timeout",
        help="Set stream idle standby timeout in ms (0 disables auto-return to standby)",
    )
    p_idle.add_argument("ms", type=int, help="Timeout in milliseconds (0..3600000, default 5000)")
    p_idle.set_defaults(func=cmd_open_idle_timeout)

    p_bench = sub.add_parser("open-bench", help="Benchmark USB 2.0 HS Bulk DMA throughput on Open Firmware")
    p_bench.add_argument("--size", type=int, default=1920 * 462 * 2, help="Frame payload bytes (default: 1920x462x2)")
    p_bench.add_argument("--frames", type=int, default=10, help="Number of frames (default: 10)")
    p_bench.add_argument("--verify", action="store_true", help="Verify byte sum on device")
    p_bench.set_defaults(func=cmd_open_bench)

    p_rs = sub.add_parser("open-reboot-stock", help="One-click switch from Open Firmware back to Stock App0")
    p_rs.set_defaults(func=cmd_open_reboot_stock)

    p_cfg = sub.add_parser("open-config", help="Show or change persistent settings (refresh rate, backlight, idle)")
    p_cfg.add_argument("--refresh", type=int, choices=(48, 55, 60), help="Panel refresh rate in Hz")
    p_cfg.add_argument("--brightness", type=int, help="Backlight at boot, 0..100 (also applied now)")
    p_cfg.add_argument("--idle-timeout", type=int, help="Standby fallback in ms after streaming stops (0 = off)")
    p_cfg.add_argument("--volatile", action="store_true",
                       help="Apply backlight/idle for this boot only (refresh rate always needs saving)")
    p_cfg.add_argument("--reboot", action="store_true", help="Reboot when a change needs it")
    p_cfg.set_defaults(func=cmd_open_config)

    p_ud = sub.add_parser("open-usb-diag",
                          help="Read USB diagnostics over EP0 (works while Bulk is stuck, 0.14+)")
    p_ud.add_argument("--reattach", action="store_true", help="Then make the device re-attach")
    p_ud.add_argument("--variant", type=int, choices=range(32),
                      help="Re-attach with this USB init variant (until reboot)")
    p_ud.set_defaults(func=cmd_open_usb_diag)

    p_reboot = sub.add_parser("open-reboot", help="Restart Open Firmware")
    p_reboot.set_defaults(func=cmd_open_reboot)

    p_confirm = sub.add_parser("open-confirm", help="Confirm the current App1 boot after checking the display")
    p_confirm.set_defaults(func=cmd_open_confirm)

    p_sota = sub.add_parser("open-ota", help="Self-OTA update AppPart1 directly from Open Firmware")
    p_sota.add_argument("firmware", type=Path, help="Path to raw firmware .bin")
    p_sota.set_defaults(func=cmd_open_ota)

    p_fps = sub.add_parser("open-fps", help="Run live animated RGB565 display FPS test on Open Firmware")
    p_fps.add_argument("--frames", type=int, default=60, help="Frames to stream (default: 60)")
    p_fps.add_argument("--brightness", type=int, default=None, help="Optional PWM7 brightness (0..100)")
    p_fps.add_argument("--vsync", action="store_true", help="Wait for TFT2 VSYNC on flip")
    p_fps.add_argument("--confirm", action="store_true", help="Confirm healthy boot (persistent App1)")
    p_fps.set_defaults(func=cmd_open_fps)

    p_pattern = sub.add_parser("open-pattern", help="Draw a firmware calibration pattern or solid color")
    p_pattern.add_argument("--color", type=rgb565_color, help="Draw one solid RRGGBB color")
    p_pattern.add_argument("--duration", type=float, default=0.0, help="Animate the marker for this many seconds")
    p_pattern.add_argument("--fps", type=float, default=10.0, help="Target animation FPS (default: 10)")
    p_pattern.add_argument("--brightness", type=int, help="Optional PWM7 brightness (0..100)")
    p_pattern.add_argument("--vsync", action="store_true", help="Wait for TFT2 VSYNC on flip")
    p_pattern.set_defaults(func=cmd_open_pattern)

    p_mir = sub.add_parser("open-mirror", help="Live-stream a region of the host screen to Trofeo Open Display")
    p_mir.add_argument("--x", type=int, default=0, help="Capture left X (default: 0)")
    p_mir.add_argument("--y", type=int, default=0, help="Capture top Y (default: 0)")
    p_mir.add_argument("--width", type=int, default=1920, help="Capture width (default: 1920)")
    p_mir.add_argument("--height", type=int, default=462, help="Capture height (default: 462)")
    p_mir.add_argument("--fps", type=float, default=20.0, help="Target FPS, 0=uncapped (default: 20)")
    p_mir.add_argument("--brightness", type=int, default=None, help="Optional PWM7 brightness (0..100)")
    p_mir.add_argument("--duration", type=float, default=0.0, help="Seconds to run, 0=forever (default: 0)")
    p_mir.add_argument("--offset-x", type=int, default=0, help="First visible portrait framebuffer column")
    p_mir.add_argument("--active-w", type=int, default=462, help="Panel active width in portrait (default: 462)")
    p_mir.add_argument("--rotate", type=int, choices=(90, 270), default=90, help="Rotation degrees (90 or 270)")
    p_mir.add_argument("--vsync", action="store_true", help="Synchronize frame flips to TFT2 VSYNC")
    p_mir.add_argument("--jpeg", action="store_true", help="Stream JPEG using the device's hardware decoder")
    p_mir.add_argument("--jpeg-quality", type=int, default=85, choices=range(1, 96), metavar="1..95")
    p_mir.add_argument("--jpeg-subsampling", choices=("4:2:0", "4:2:2", "4:4:4"), default="4:2:0")
    p_mir.add_argument("--partial", action="store_true", help="Use V0.8 3-thread partial refresh + buffer age")
    p_mir.add_argument("--capture", choices=("auto", "dxgi", "bitblt"), default="auto",
                       help="Windows capture backend for --partial (default: auto)")
    p_mir.add_argument("--partial-mode", choices=("auto", "raw", "jpeg"), default="auto",
                       help="Partial rect codec selection (default: auto)")
    p_mir.add_argument("--refine-delay", type=float, default=0.5,
                       help="Seconds idle before lossless refinement of JPEG tiles (0 disables)")
    p_mir.add_argument("--confirm", action="store_true", help="Confirm healthy boot (persistent App1)")
    p_mir.set_defaults(func=cmd_open_mirror)

    return ap


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except KeyboardInterrupt:
        return 130
    except Exception as exc:
        print(f"[FATAL] {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
