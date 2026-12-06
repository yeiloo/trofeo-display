#!/usr/bin/env python3
"""Partial-refresh showcase: a 60 Hz animated panel that only sends the rectangles that change.

The right-hand "heat map" shows the rectangles that were actually sent over USB in the last
frames (recorded at the RECT_RAW / RECT_JPEG calls), so what you see is what went over the wire.

    python partial_showcase.py                      # stream to the screen (needs TDOF >= 0.8)
    python partial_showcase.py --rotate 180         # if the picture is upside down
    python partial_showcase.py --preview out.mp4    # no hardware: render a preview with ffmpeg

Tip: `trofeo open-config --refresh 60 --reboot` first; 60 Hz suits small-area animation.
"""

from __future__ import annotations

import argparse
import math
import subprocess
import threading
import time
from collections import deque
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

from trofeo.open_protocol import FB_HEIGHT, FB_WIDTH, OpenTrofeoDevice, PresentState
from trofeo.pipeline import PartialStreamPipeline

W, H = 1920, 462                      # logical landscape canvas
TILE = 64
GRID_COLS, GRID_ROWS = W // TILE, (H + TILE - 1) // TILE   # 30 x 8

# ---------------------------------------------------------------- palette
BG_TOP, BG_BOT = (6, 10, 16), (10, 17, 30)
CARD, CARD_EDGE = (11, 19, 31), (30, 44, 62)
DIM, TEXT, MUTED = (40, 56, 78), (226, 236, 246), (122, 140, 162)
TEAL, AMBER, PINK = (71, 229, 187), (255, 184, 76), (255, 92, 160)

WEEK = "一二三四五六日"


def _font(size: int, kind: str = "num") -> ImageFont.FreeTypeFont:
    cands = {
        "num": ["/System/Library/Fonts/Supplemental/DIN Alternate Bold.ttf", "/System/Library/Fonts/SFNSMono.ttf",
                "C:/Windows/Fonts/bahnschrift.ttf", "C:/Windows/Fonts/consolab.ttf",
                "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf"],
        "mono": ["/System/Library/Fonts/SFNSMono.ttf", "/System/Library/Fonts/Menlo.ttc",
                 "C:/Windows/Fonts/consola.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"],
        "cjk": ["/System/Library/Fonts/Hiragino Sans GB.ttc", "/System/Library/Fonts/STHeiti Medium.ttc",
                "C:/Windows/Fonts/msyh.ttc", "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"],
    }[kind]
    for path in cands:
        if Path(path).exists():
            return ImageFont.truetype(path, size)
    return ImageFont.load_default(size)


def _mix(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def _ease(t: float) -> float:
    t = min(1.0, max(0.0, t))
    return 1 - (1 - t) ** 3


# ---------------------------------------------------------------- wire recorder
@dataclass
class _Sent:
    t: float
    rects: list[tuple[int, int, int, int]]
    nbytes: int


class WireRecorder:
    """Wraps a device (real or fake) and records every rectangle that is actually sent."""

    def __init__(self, dev, clock):
        self._dev, self._clock = dev, clock
        self._cur: list[tuple[int, int, int, int]] = []
        self._cur_bytes = 0
        self._lock = threading.Lock()
        self.history: deque[_Sent] = deque(maxlen=240)

    def __getattr__(self, name):
        return getattr(self._dev, name)

    def send_rect_raw(self, x, y, w, h, payload, **kw):
        self._cur.append((x, y, w, h)); self._cur_bytes += 512 + len(payload)
        return self._dev.send_rect_raw(x, y, w, h, payload, **kw)

    def send_rect_jpeg(self, x, y, w, h, payload, **kw):
        self._cur.append((x, y, w, h)); self._cur_bytes += 512 + len(payload)
        return self._dev.send_rect_jpeg(x, y, w, h, payload, **kw)

    def present(self, generation, **kw):
        st = self._dev.present(generation, **kw)
        with self._lock:
            self.history.append(_Sent(self._clock(), self._cur, self._cur_bytes + 512))
        self._cur, self._cur_bytes = [], 0
        return st

    def since(self, t0: float) -> list[_Sent]:
        with self._lock:
            return [s for s in self.history if s.t > t0]


class FakeDevice:
    """Stands in for the screen in --preview: triple buffer ages like the firmware."""

    def __init__(self):
        self.gen, self.n = 0, 0

    def _state(self):
        return PresentState(front_addr=0x200000, back_age=0 if self.n < 3 else 3,
                            generation=self.gen, back_addr=0x400000)

    def query_present(self):
        return self._state()

    def send_rect_raw(self, *a, **k):
        pass

    send_rect_jpeg = send_rect_raw

    def present(self, generation, **kw):
        self.gen += 1; self.n += 1
        return self._state()


def native_rect_to_cells(x, y, w, h):
    """Native (544x1920 portrait) rect -> logical 64px tile cells (rows 0..7, cols 0..29)."""
    if x >= H:
        return None
    lx0, lx1 = W - (y + h), W - y                 # native row -> logical x (rot90 CCW)
    ly0, ly1 = x, min(x + w, H)                   # native col -> logical y
    return ly0 // TILE, (ly1 - 1) // TILE, lx0 // TILE, (lx1 - 1) // TILE, (lx1 - lx0) * (ly1 - ly0)


# ---------------------------------------------------------------- scene
class Showcase:
    def __init__(self):
        self.bg = self._background()
        self.f_clock = _font(176)
        self.f_sec = _font(96)
        self.f_ring = _font(110)
        self.f_mono = _font(26, "mono")
        self.f_cjk = _font(24, "cjk")
        self.f_cjk_s = _font(18, "cjk")
        self.digits = self._digit_strip(self.f_sec, TEXT)
        self.comet = self._sprite(16, TEAL)
        self.heat = np.zeros((GRID_ROWS, GRID_COLS), dtype=np.float32)
        self.cpu_shown, self.cpu_target, self._cpu_t = 20.0, 20.0, -1.0
        self._ring_cache: tuple[int, np.ndarray] | None = None
        self._clock_cache: tuple[str, np.ndarray] | None = None
        self._stats_cache: tuple[int, np.ndarray] | None = None
        self._last_heat_t = 0.0
        self.peaks = np.zeros(36, dtype=np.float32)
        self.lit_t = np.full((GRID_ROWS, GRID_COLS), -9.0)

    # ---------- static
    def _background(self) -> np.ndarray:
        g = np.linspace(0, 1, H, dtype=np.float32)[:, None, None]
        arr = (np.array(BG_TOP, np.float32) * (1 - g) + np.array(BG_BOT, np.float32) * g)
        arr = np.repeat(arr, W, axis=1)
        arr[8::32, 8::32] += 10
        img = Image.fromarray(arr.clip(0, 255).astype(np.uint8))
        d = ImageDraw.Draw(img)
        cards = [(24, 24, 616, 438), (640, 24, 1024, 438), (1048, 24, 1520, 438), (1544, 24, 1896, 438)]
        for c in cards:
            d.rounded_rectangle(c, 18, fill=CARD, outline=CARD_EDGE, width=2)
        lab, cjk = _font(18, "mono"), _font(20, "cjk")
        d.text((52, 46), "LOCAL TIME", font=lab, fill=MUTED)
        d.text((668, 46), "CPU LOAD", font=lab, fill=MUTED)
        d.text((1076, 46), "SPECTRUM", font=lab, fill=MUTED)
        d.text((1572, 44), "局部刷新热区", font=cjk, fill=TEXT)
        d.text((1572, 72), "亮起 = 这一刻真正经 USB 发出去的区域", font=_font(15, "cjk"), fill=MUTED)
        now = datetime.now()
        d.text((56, 300), f"{now:%Y-%m-%d}  星期{WEEK[now.weekday()]}", font=_font(30, "cjk"), fill=MUTED)
        d.text((56, 384), "TROFEO DISPLAY · OPEN FIRMWARE", font=lab, fill=DIM)
        # ring track
        cx, cy, r = 832, 246, 140
        big = Image.new("RGBA", (2 * 2 * (r + 20),) * 2, (0, 0, 0, 0))
        bd = ImageDraw.Draw(big)
        R = 2 * (r + 20)
        bd.ellipse((R - 2 * r, R - 2 * r, R + 2 * r, R + 2 * r), outline=DIM + (255,), width=36)
        for k in range(60):
            a = math.radians(k * 6 - 90)
            r0, r1 = 2 * r - 60, 2 * r - (48 if k % 5 else 40)
            bd.line((R + r0 * math.cos(a), R + r0 * math.sin(a), R + r1 * math.cos(a), R + r1 * math.sin(a)),
                    fill=(48, 66, 90, 255), width=3)
        small = big.resize((R, R), Image.Resampling.LANCZOS)
        img.paste(small, (cx - R // 2, cy - R // 2), small)
        # heat grid frame
        d.rectangle((1598, 126, 1600 + GRID_COLS * 8 + 1, 128 + GRID_ROWS * 8 + 1), outline=CARD_EDGE)
        sf = _font(24, "cjk")
        for i, k in enumerate(("每帧发送", "USB 流量", "刷新")):
            d.text((1572, 236 + i * 46), k, font=sf, fill=MUTED)
        return np.asarray(img, dtype=np.uint8).copy()

    def _digit_strip(self, font, color) -> np.ndarray:
        cw, ch = 62, 104
        img = Image.new("RGB", (cw, ch * 11), CARD)
        d = ImageDraw.Draw(img)
        for i in range(11):
            s = str(i % 10)
            bw = d.textlength(s, font=font)
            d.text(((cw - bw) / 2, i * ch + 2), s, font=font, fill=color)
        return np.asarray(img).copy()

    @staticmethod
    def _sprite(size, color) -> np.ndarray:
        s = size * 2 + 1
        yy, xx = np.mgrid[0:s, 0:s] - size
        d = np.sqrt(xx * xx + yy * yy) / size
        a = np.clip(1 - d, 0, 1) ** 2.2
        core = np.clip(1 - d * 4, 0, 1)
        rgb = np.array(color, np.float32)[None, None, :] * (1 - core[..., None]) + 255 * core[..., None]
        return np.dstack([rgb, a[..., None] * 255]).astype(np.float32)

    @staticmethod
    def _blend(frame, spr, cx, cy, alpha=1.0):
        s = spr.shape[0] // 2
        x0, y0 = int(cx) - s, int(cy) - s
        sub = frame[y0:y0 + spr.shape[0], x0:x0 + spr.shape[1]].astype(np.float32)
        a = spr[..., 3:4] / 255 * alpha
        frame[y0:y0 + spr.shape[0], x0:x0 + spr.shape[1]] = (sub + (spr[..., :3] - sub) * a).astype(np.uint8)

    # ---------- dynamic
    def _clock(self, frame, now: datetime, t: float):
        hm = f"{now:%H:%M}"
        if not self._clock_cache or self._clock_cache[0] != hm:
            img = Image.new("RGB", (400, 170), CARD)
            ImageDraw.Draw(img).text((0, -18), hm, font=self.f_clock, fill=TEXT)
            self._clock_cache = (hm, np.asarray(img).copy())
        frame[100:270, 52:452] = self._clock_cache[1]
        # seconds odometer: roll into the new digit during the first 0.35 s of each second
        frac = now.microsecond / 1e6
        roll = _ease(frac / 0.35)
        sec = now.second
        cw, ch = 62, 104
        for i, (cur, prev) in enumerate(((sec // 10, ((sec - 1) % 60) // 10), (sec % 10, (sec - 1) % 10))):
            if cur == prev:
                off = cur * ch
            else:
                start = prev * ch if cur != 0 else prev * ch
                end = cur * ch if cur != 0 else 10 * ch
                off = int(start + (end - start) * roll)
            frame[150:150 + ch, 452 + i * cw:452 + (i + 1) * cw] = self.digits[off:off + ch]
        # seconds sweep bar
        x0, x1, y = 56, 584, 360
        frame[y:y + 4, x0:x1] = DIM
        px = x0 + int((x1 - x0) * (now.second + frac) / 60)
        frame[y:y + 4, x0:px] = TEAL
        self._blend(frame, self.comet, px, y + 2, 0.9)

    def _ring(self, frame, t: float):
        self.cpu_shown += (self.cpu_target - self.cpu_shown) * 0.08
        v = int(round(self.cpu_shown * 2))  # cache key: 0.5 % steps
        cx, cy, r = 832, 246, 140
        if not self._ring_cache or self._ring_cache[0] != v:
            R = 2 * (r + 20)
            big = Image.new("RGBA", (2 * R, 2 * R), (0, 0, 0, 0))
            bd = ImageDraw.Draw(big)
            end = -90 + 360 * v / 200
            col = _mix(TEAL, AMBER, min(1, max(0, (v / 2 - 50) / 40)))
            bd.arc((R - 2 * r, R - 2 * r, R + 2 * r, R + 2 * r), -90, end, fill=col + (255,), width=36)
            small = big.resize((R, R), Image.Resampling.LANCZOS)
            base = Image.fromarray(self.bg[cy - R // 2:cy + R // 2, cx - R // 2:cx + R // 2])
            base.paste(small, (0, 0), small)
            d = ImageDraw.Draw(base)
            s = f"{v // 2}"
            bw = d.textlength(s, font=self.f_ring)
            d.text((R / 2 - bw / 2 - 12, R / 2 - 72), s, font=self.f_ring, fill=TEXT)
            d.text((R / 2 + bw / 2 - 8, R / 2 - 18), "%", font=self.f_mono, fill=MUTED)
            self._ring_cache = (v, np.asarray(base.convert("RGB")).copy())
        R = self._ring_cache[1].shape[0]
        frame[cy - R // 2:cy + R // 2, cx - R // 2:cx + R // 2] = self._ring_cache[1]
        # comet with a fading tail, one turn every 3 s
        for k in range(3, -1, -1):
            a = (t - k * 0.025) / 3.0 * 2 * math.pi - math.pi / 2
            self._blend(frame, self.comet, cx + r * math.cos(a), cy + r * math.sin(a), (1 - k / 4) ** 1.6)

    def _spectrum(self, frame, t: float):
        x0, y0, w, h = 1076, 104, 416, 300
        n = 36
        bw = w / n
        tile = np.empty((h, w, 3), np.uint8)
        tile[:] = CARD
        base_y = int(h * 0.72)
        i = np.arange(n, dtype=np.float32)
        lvl = (0.45 + 0.30 * np.sin(t * 2.1 + i * 0.35) + 0.18 * np.sin(t * 5.3 - i * 0.8)
               + 0.12 * np.sin(t * 9.7 + i * 1.7)) * (1.0 - i / n * 0.45)
        beat = max(0.0, math.sin(t * math.pi * 2 * 1.9)) ** 8
        lvl = np.clip(lvl + beat * 0.35 * np.exp(-i / 9), 0.04, 1.0)
        self.peaks = np.maximum(self.peaks - 0.012, lvl)
        grad = np.linspace(0, 1, base_y, dtype=np.float32)[::-1, None]
        cols = (np.array(TEAL, np.float32) * (1 - grad) + np.array(PINK, np.float32) * grad).astype(np.uint8)
        for k in range(n):
            bx0, bx1 = int(k * bw + 2), int((k + 1) * bw - 2)
            bh = int(lvl[k] * (base_y - 8))
            tile[base_y - bh:base_y, bx0:bx1] = cols[base_y - bh:base_y][:, None, :]
            rh = min(bh // 3, h - base_y - 4)              # dim reflection
            tile[base_y + 4:base_y + 4 + rh, bx0:bx1] = (cols[base_y - rh:base_y][::-1] * 0.22).astype(np.uint8)[:, None, :]
            py = max(0, base_y - int(self.peaks[k] * (base_y - 8)) - 6)
            tile[py:py + 3, bx0:bx1] = TEXT
        frame[y0:y0 + h, x0:x0 + w] = tile

    def _heatmap(self, frame, sent: list[_Sent], t: float):
        # on/off cells (held 0.12 s) instead of a fading glow, so the map itself stays cheap to send
        for s in sent:
            for r in s.rects:
                c = native_rect_to_cells(*r)
                if c:
                    r0, r1, c0, c1, _ = c
                    self.lit_t[r0:r1 + 1, c0:c1 + 1] = s.t
        lit = self.lit_t > t - 0.12
        gx, gy, cs = 1600, 128, 8                       # exactly 4 x 1 refresh tiles
        for rr in range(GRID_ROWS):
            for cc in range(GRID_COLS):
                y, x = gy + rr * cs, gx + cc * cs
                frame[y + 1:y + cs, x + 1:x + cs] = TEAL if lit[rr, cc] else DIM

    def _stats(self, frame, recorder: WireRecorder, t: float):
        key = int(t * 2)                    # refresh the numbers 2x per second, easier to read
        if not self._stats_cache or self._stats_cache[0] != key:
            win = recorder.since(t - 1.0)
            fps = len(win)
            mbs = sum(s.nbytes for s in win) / 1e6
            area = 0
            for s in win:
                for r in s.rects:
                    c = native_rect_to_cells(*r)
                    if c:
                        area += c[4]
            pct = area / max(1, len(win)) / (W * H) * 100
            img = Image.new("RGB", (160, 150), CARD)
            d = ImageDraw.Draw(img)
            for i, (v, col) in enumerate(((f"{pct:4.1f} %", TEAL), (f"{mbs:4.1f} MB/s", TEXT), (f"{fps:3d} FPS", TEXT))):
                tw = d.textlength(v, font=self.f_mono)
                d.text((160 - tw, i * 46 + 4), v, font=self.f_mono, fill=col)
            self._stats_cache = (key, np.asarray(img).copy())
        frame[230:380, 1712:1872] = self._stats_cache[1]

    def render(self, t: float, now: datetime, recorder: WireRecorder, cpu: float | None) -> np.ndarray:
        if cpu is not None:
            self.cpu_target = cpu
        frame = self.bg.copy()
        self._clock(frame, now, t)
        self._ring(frame, t)
        self._spectrum(frame, t)
        self._heatmap(frame, recorder.since(t - 1 / 30), t)
        self._stats(frame, recorder, t)
        return frame


def to_native(frame: np.ndarray, rotate180: bool) -> np.ndarray:
    if rotate180:
        frame = frame[::-1, ::-1]
    out = np.zeros((FB_HEIGHT, FB_WIDTH, 3), np.uint8)
    out[:, :H] = np.rot90(frame, 1)
    return out


# ---------------------------------------------------------------- main
def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--fps", type=float, default=0,
                    help="frame cap; 0 (default) follows the panel's VSYNC, a fixed 60 beats against 59.9 Hz and drops frames")
    ap.add_argument("--duration", type=float, default=0, help="seconds, 0 = until Ctrl+C")
    ap.add_argument("--mode", choices=("raw", "auto", "jpeg"), default="jpeg",
                    help="jpeg (default): hardware-decoded rects, ~60 FPS at a few MB/s; raw: lossless exact tiles")
    ap.add_argument("--rotate", type=int, choices=(0, 180), default=0)
    ap.add_argument("--host", help="stream over Wi-Fi through an ESP32-S3 bridge at this address")
    ap.add_argument("--preview", type=Path, help="render to this .mp4 instead of a device (needs ffmpeg)")
    ap.add_argument("--seconds", type=float, default=12, help="preview length")
    args = ap.parse_args()

    scene = Showcase()
    try:
        import psutil
        psutil.cpu_percent(interval=None)
    except ImportError:
        psutil = None

    if args.preview:
        clock_t = [0.0]
        rec = WireRecorder(FakeDevice(), lambda: clock_t[0])
        ff = subprocess.Popen(["ffmpeg", "-y", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "rgb24",
                               "-s", f"{W}x{H}", "-r", str(args.fps), "-i", "-", "-c:v", "libx264",
                               "-pix_fmt", "yuv420p", "-crf", "16", str(args.preview)], stdin=subprocess.PIPE)
        t_start = datetime.now().timestamp()
        n = int(args.seconds * args.fps)

        def source():
            for i in range(n):
                t = i / args.fps
                clock_t[0] = t
                cpu = 30 + 25 * math.sin(t * 0.7) + 12 * math.sin(t * 2.3) if i % 15 == 0 else None
                frame = scene.render(t, datetime.fromtimestamp(t_start + t), rec, cpu)
                ff.stdin.write(frame.tobytes())
                yield to_native(frame, args.rotate == 180), True, t
                time.sleep(0.004)          # let the pipeline threads catch up so the heat map is current

        st = PartialStreamPipeline(rec, mode=args.mode, vsync=False, hold=True).run_source(source())
        ff.stdin.close(); ff.wait()
        areas = [sum(c[4] for r in s.rects if (c := native_rect_to_cells(*r))) for s in rec.history]
        tail = areas[30:] or areas
        print(f"preview -> {args.preview}  frames={st.frames_presented}  "
              f"avg sent area {np.mean(tail) / (W * H) * 100:.1f}%  max {np.max(tail) / (W * H) * 100:.1f}%")
        return

    if args.host:
        from trofeo.net_device import NetTrofeoDevice
        device = NetTrofeoDevice(args.host)
    else:
        device = OpenTrofeoDevice(timeout_ms=3000)
    with device as dev:
        info = dev.get_info()
        if not (info.supports_rect_raw and info.supports_rect_jpeg):
            raise SystemExit(f"Firmware {info.fw_ver} has no partial refresh (needs TDOF 0.8 or newer)")
        print(f"{info.fw_ver}: streaming partial-refresh showcase, Ctrl+C to stop")
        t0 = time.monotonic()
        rec = WireRecorder(dev, lambda: time.monotonic() - t0)
        interval = 1 / args.fps if args.fps > 0 else 0
        deadline = t0 + args.duration if args.duration > 0 else math.inf

        def source():
            next_cpu = 0.0
            while True:
                tick = time.monotonic()
                if tick >= deadline:
                    return
                t = tick - t0
                cpu = None
                if psutil and t >= next_cpu:
                    cpu, next_cpu = psutil.cpu_percent(interval=None), t + 0.5
                frame = scene.render(t, datetime.now(), rec, cpu)
                yield to_native(frame, args.rotate == 180), True, t
                if interval:
                    sleep = tick + interval - time.monotonic()
                    if sleep > 0:
                        time.sleep(sleep)

        def report(st):
            print(f"  {st.frames_presented / max(1e-6, st.elapsed_s):5.1f} FPS presented | "
                  f"{st.wire_bytes / max(1e-6, st.elapsed_s) / 1e6:5.2f} MB/s | raw={st.rects_raw} jpeg={st.rects_jpeg}",
                  flush=True)

        try:
            PartialStreamPipeline(rec, mode=args.mode, vsync=True, hold=True).run_source(
                source(), drop_old=True, on_report=report)
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
