"""Host-side pacing for display tests and Windows desktop mirroring."""

from __future__ import annotations

import math
import platform
import struct
import time

from .open_protocol import FB_HEIGHT, FB_WIDTH, MAX_JPEG_BYTES, OpenTrofeoDevice


def build_animated_rgb565_frames(num_frames: int = 8, *, framebuffer_width: int = FB_WIDTH) -> list[bytes]:
    """Pre-build distinct RGB565 frames for the USB throughput test."""
    palette = [
        0xF800,  # Red
        0x07E0,  # Green
        0x001F,  # Blue
        0xFFE0,  # Yellow
        0x07FF,  # Cyan
        0xF81F,  # Magenta
        0xFFFF,  # White
        0xFD20,  # Orange
    ]
    solid_rows = [struct.pack("<H", col) * framebuffer_width for col in palette]
    white_row = struct.pack("<H", 0xFFFF) * framebuffer_width
    black_row = bytes(framebuffer_width * 2)

    frames: list[bytes] = []
    band_h = FB_HEIGHT // len(palette)  # 240 rows per bar
    for f in range(num_frames):
        shift_bars = f % len(palette)
        chunks: list[bytes] = []
        # Top white border (8 rows)
        chunks.append(white_row * 8)
        for b in range(len(palette)):
            row = solid_rows[(b + shift_bars) % len(palette)]
            rows = band_h - (8 if b == 0 else 0) - (8 if b == len(palette) - 1 else 0)
            # Insert a moving black-and-white ticker bar inside bar 0 for motion clarity
            if b == (f % len(palette)):
                chunks.append(row * max(0, rows - 24))
                chunks.append(black_row * 12)
                chunks.append(white_row * 12)
            else:
                chunks.append(row * rows)
        # Bottom white border (8 rows)
        chunks.append(white_row * 8)
        frame = b"".join(chunks)
        assert len(frame) == framebuffer_width * FB_HEIGHT * 2
        frames.append(frame)
    return frames


def run_fps_test(
    dev: OpenTrofeoDevice,
    *,
    frames: int = 60,
    brightness: int | None = None,
    wait_vsync: bool = False,
) -> tuple[float, float]:
    """Stream animated RGB565 frames over USB and return (avg_fps, MiB/s)."""
    fb_width = dev.get_info().framebuffer_width
    if brightness is not None:
        dev.set_brightness(brightness)
    ring = build_animated_rgb565_frames(8, framebuffer_width=fb_width)
    t0 = time.perf_counter()
    for i in range(frames):
        dev.send_raw_frame(ring[i % len(ring)], wait_vsync=wait_vsync)
    dt = time.perf_counter() - t0
    fps = frames / dt
    mb_s = frames * len(ring[0]) / (1024 * 1024) / dt
    return fps, mb_s


def run_pattern_test(
    dev: OpenTrofeoDevice, *, fps: float, duration_s: float, wait_vsync: bool = False
) -> tuple[int, float]:
    """Animate a small marker in the firmware-rendered calibration frame."""
    # Prepare both buffers before timing so the first full redraw stays out of the measurement.
    dev.draw_test_pattern(wait_vsync=wait_vsync)
    dev.draw_test_pattern(wait_vsync=wait_vsync)
    start = time.perf_counter()
    end = start + duration_s
    interval = 1.0 / fps
    sent = 0
    while (frame_start := time.perf_counter()) < end:
        sent += 1
        dev.draw_test_pattern(sent, wait_vsync=wait_vsync)
        delay = min(frame_start + interval, end) - time.perf_counter()
        if delay > 0:
            time.sleep(delay)
    return sent, sent / (time.perf_counter() - start)


def run_screen_mirror(
    dev: OpenTrofeoDevice,
    *,
    x: int = 0,
    y: int = 0,
    width: int = 1920,
    height: int = 462,
    fps: float = 15.0,
    brightness: int | None = None,
    duration_s: float = 0.0,
    active_x_offset: int = 0,
    active_w: int = 462,
    rotate: int = 90,
    wait_vsync: bool = False,
    jpeg: bool = False,
    jpeg_quality: int = 85,
    jpeg_subsampling: str = "4:2:0",
    partial: bool = False,
    capture_backend: str = "auto",
    partial_mode: str = "auto",
    refine_delay_s: float = 0.5,
) -> tuple[int, float]:
    """Stream a live region of the host screen to the Trofeo Open Display."""
    if platform.system() != "Windows":
        raise NotImplementedError("Live desktop capture currently requires Windows")
    if not math.isfinite(fps) or fps < 0 or not math.isfinite(duration_s) or duration_s < 0:
        raise ValueError("FPS and duration must be finite and nonnegative")
    try:
        from .capture_win import WinScreenCaptureNp
    except ModuleNotFoundError as exc:
        if exc.name != "numpy":
            raise
        raise RuntimeError("Install the host's stream extra to use open-mirror") from exc

    info = dev.get_info()
    if partial:
        if not (info.supports_rect_raw and info.supports_rect_jpeg) or info.framebuffer_width != FB_WIDTH:
            raise RuntimeError("The device firmware does not support V0.8 partial refresh")
        from .pipeline import PartialStreamPipeline

        cap = None
        if capture_backend in ("auto", "dxgi"):
            try:
                from .capture_dxgi import WinDxgiCapture
                cap = WinDxgiCapture(
                    x, y, width, height,
                    active_x_offset=active_x_offset,
                    active_w=active_w,
                    rotate=rotate,
                    framebuffer_width=info.framebuffer_width,
                )
            except OSError:
                if capture_backend == "dxgi":
                    raise
        if cap is None:
            cap = WinScreenCaptureNp(
                x, y, width, height,
                active_x_offset=active_x_offset,
                active_w=active_w,
                rotate=rotate,
                framebuffer_width=info.framebuffer_width,
            )

        frame_interval = (1.0 / fps) if fps > 0 else 0.0
        with cap:
            if brightness is not None:
                dev.set_brightness(brightness)
            t_start = time.perf_counter()
            deadline = t_start + duration_s if duration_s else math.inf

            def frame_gen():
                while True:
                    t_loop = time.perf_counter()
                    if t_loop >= deadline:
                        break
                    timeout_ms = int(min(16, max(1, frame_interval * 1000))) if frame_interval > 0 else 8
                    native, changed = cap.grab_native_rgb(timeout_ms=timeout_ms)
                    yield native, changed, time.monotonic()
                    if frame_interval > 0:
                        sleep_s = min(t_loop + frame_interval, deadline) - time.perf_counter()
                        if sleep_s > 0:
                            time.sleep(sleep_s)

            def report(st):
                mb_s = st.wire_bytes / (1024 * 1024) / max(1e-6, st.elapsed_s)
                cur_fps = st.frames_captured / max(1e-6, st.elapsed_s)
                print(
                    f"[MIRROR-PARTIAL] {cur_fps:5.1f} cap FPS | presented={st.frames_presented} "
                    f"skipped={st.frames_skipped} | {mb_s:5.2f} MiB/s | "
                    f"raw={st.rects_raw} jpeg={st.rects_jpeg} refine={st.refinements}",
                    flush=True,
                )

            pipe = PartialStreamPipeline(
                dev,
                jpeg_quality=jpeg_quality,
                jpeg_subsampling=jpeg_subsampling,
                refine_delay_s=refine_delay_s,
                mode=partial_mode,
                vsync=wait_vsync,
                hold=True,
            )
            st = pipe.run_source(frame_gen(), drop_old=True, on_report=report)
            return st.frames_captured, st.frames_captured / st.elapsed_s
    if jpeg:
        if not info.supports_jpeg or info.framebuffer_width != FB_WIDTH:
            raise RuntimeError("The device firmware does not support native hardware JPEG")
        try:
            import PIL  # noqa: F401
        except ModuleNotFoundError as exc:
            raise RuntimeError("Install the host's stream extra to use JPEG") from exc
        if not 1 <= jpeg_quality <= 95 or jpeg_subsampling not in ("4:2:0", "4:2:2", "4:4:4"):
            raise ValueError("JPEG requires quality 1..95 and subsampling 4:2:0, 4:2:2, or 4:4:4")

    frame_interval = (1.0 / fps) if fps > 0 else 0.0
    sent = 0
    sent_since_report = 0
    bytes_since_report = 0

    with WinScreenCaptureNp(
        x, y, width, height,
        active_x_offset=active_x_offset,
        active_w=active_w,
        rotate=rotate,
        framebuffer_width=info.framebuffer_width,
    ) as cap:
        if brightness is not None:
            dev.set_brightness(brightness)
        t_start = t_report = time.perf_counter()
        deadline = t_start + duration_s if duration_s else math.inf
        while True:
            t_loop = time.perf_counter()
            if t_loop >= deadline:
                break
            if jpeg:
                frame = cap.grab_jpeg(quality=jpeg_quality, subsampling=jpeg_subsampling)
                if len(frame) > MAX_JPEG_BYTES:
                    raise RuntimeError("JPEG exceeds the 512 KiB device limit. Lower --jpeg-quality.")
                dev.send_jpeg_frame(frame, vsync=wait_vsync)
                bytes_since_report += (len(frame) + 511) & ~511
            else:
                frame = cap.grab_frame()
                dev.send_raw_frame(frame, wait_vsync=wait_vsync)
                bytes_since_report += len(frame)
            sent += 1
            sent_since_report += 1

            now = time.perf_counter()
            if now - t_report >= 2.0:
                cur_fps = sent_since_report / (now - t_report)
                cur_mb = bytes_since_report / (1024 * 1024) / (now - t_report)
                print(
                    f"[MIRROR] live {cur_fps:5.1f} FPS | {cur_mb:5.2f} MiB/s | "
                    f"region=({x},{y} {width}x{height}) total={sent}",
                    flush=True,
                )
                t_report = now
                sent_since_report = 0
                bytes_since_report = 0

            if frame_interval > 0:
                sleep_s = min(t_loop + frame_interval, deadline) - time.perf_counter()
                if sleep_s > 0:
                    time.sleep(sleep_s)

    total_dt = max(1e-6, time.perf_counter() - t_start)
    return sent, sent / total_dt
