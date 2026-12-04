"""Buffer-age partial refresh planner, tile diffing, and progressive refinement (V0.8)."""

from __future__ import annotations

from collections import deque
from dataclasses import dataclass
from io import BytesIO
import time

import numpy as np

from .framebuffer import rgb_to_vyuy
from .open_protocol import FB_BYTES, FB_HEIGHT, FB_WIDTH, OpenTrofeoDevice, PresentState

TILE_SIZE = 64
TILE_COLS = (FB_WIDTH + TILE_SIZE - 1) // TILE_SIZE   # 9 (8*64 + 32 = 544)
TILE_ROWS = (FB_HEIGHT + TILE_SIZE - 1) // TILE_SIZE  # 30 (30*64 = 1920)
MAX_RECT_JPEG_SCRATCH_BYTES = 0x0007C000  # 496 KiB firmware scratch for non-full-width RECT_JPEG


@dataclass(frozen=True)
class Rect:
    x: int
    y: int
    width: int
    height: int

    @property
    def area(self) -> int:
        return self.width * self.height

    @property
    def raw_bytes(self) -> int:
        return self.width * self.height * 2

    def is_full_width(self) -> bool:
        return self.x == 0 and self.width == FB_WIDTH


@dataclass(frozen=True)
class PushMetrics:
    skipped: bool
    rects_raw: int
    rects_jpeg: int
    wire_bytes: int
    front_addr: int
    generation: int
    back_age: int


def tile_bounds(row: int, col: int) -> tuple[int, int, int, int]:
    """Return (x, y, width, height) for a 64x64 tile clamped to 544x1920."""
    x = col * TILE_SIZE
    y = row * TILE_SIZE
    w = min(TILE_SIZE, FB_WIDTH - x)
    h = min(TILE_SIZE, FB_HEIGHT - y)
    return x, y, w, h


def diff_tile_mask(prev_rgb: np.ndarray | None, curr_rgb: np.ndarray) -> np.ndarray:
    """Compute a boolean (TILE_ROWS, TILE_COLS) mask of changed 64x64 tiles."""
    if prev_rgb is None:
        return np.ones((TILE_ROWS, TILE_COLS), dtype=bool)
    diff = np.any(prev_rgb != curr_rgb, axis=2)
    mask = np.zeros((TILE_ROWS, TILE_COLS), dtype=bool)
    # Vectorized check for the first 8 full 64-wide columns (512 px)
    full_cols = TILE_COLS - 1
    full_w = full_cols * TILE_SIZE
    mask[:, :full_cols] = diff[:, :full_w].reshape(TILE_ROWS, TILE_SIZE, full_cols, TILE_SIZE).any(axis=(1, 3))
    # Last 32-px column (512..544)
    rem_w = FB_WIDTH - full_w
    mask[:, full_cols] = diff[:, full_w:].reshape(TILE_ROWS, TILE_SIZE, rem_w).any(axis=(1, 2))
    return mask


def coalesce_tiles(mask: np.ndarray) -> list[Rect]:
    """Merge adjacent dirty tiles into compact, non-overlapping, 16px-aligned Rects."""
    if not np.any(mask):
        return []
    if np.all(mask):
        return [Rect(0, 0, FB_WIDTH, FB_HEIGHT)]

    active: dict[tuple[int, int], list[int]] = {}
    rects: list[Rect] = []
    for r in range(TILE_ROWS):
        row = mask[r]
        y = r * TILE_SIZE
        h = min(TILE_SIZE, FB_HEIGHT - y)
        runs: list[tuple[int, int]] = []
        c = 0
        while c < TILE_COLS:
            if not row[c]:
                c += 1
                continue
            start_c = c
            while c < TILE_COLS and row[c]:
                c += 1
            x0 = start_c * TILE_SIZE
            x1 = min(c * TILE_SIZE, FB_WIDTH)
            runs.append((x0, x1 - x0))

        run_set = set(runs)
        # Flush active rects that don't continue on this row
        for key in list(active.keys()):
            if key not in run_set:
                ry, rh = active.pop(key)
                rects.append(Rect(key[0], ry, key[1], rh))
        # Extend continuing runs or open new ones
        for key in runs:
            if key in active:
                active[key][1] += h
            else:
                active[key] = [y, h]

    for (x, w), (ry, rh) in active.items():
        rects.append(Rect(x, ry, w, rh))
    rects.sort(key=lambda rect: (rect.y, rect.x))
    return rects


def split_rect_for_jpeg(rect: Rect) -> list[Rect]:
    """Split a non-full-width rect vertically if it exceeds firmware JPEG scratch capacity."""
    if rect.is_full_width() or rect.raw_bytes <= MAX_RECT_JPEG_SCRATCH_BYTES:
        return [rect]
    max_rows = (MAX_RECT_JPEG_SCRATCH_BYTES // (rect.width * 2)) & ~15
    max_rows = max(16, max_rows)
    out: list[Rect] = []
    y = rect.y
    end_y = rect.y + rect.height
    while y < end_y:
        h = min(max_rows, end_y - y)
        out.append(Rect(rect.x, y, rect.width, h))
        y += h
    return out


def is_text_like_patch(patch_rgb: np.ndarray) -> bool:
    """Fast heuristic: small UI/text patches benefit from lossless RECT_RAW."""
    h, w, _ = patch_rgb.shape
    area = w * h
    if area <= 64 * 128:
        return True
    if area > 192 * 544:
        return False
    # Sample luma on a strided grid for speed
    sample = patch_rgb[::2, ::2]
    luma = (sample[:, :, 0].astype(np.int16) * 77 + sample[:, :, 1].astype(np.int16) * 150
            + sample[:, :, 2].astype(np.int16) * 29) >> 8
    dx = np.abs(np.diff(luma, axis=1))
    dy = np.abs(np.diff(luma, axis=0))
    flat_ratio = float(np.mean(dx == 0)) * 0.5 + float(np.mean(dy == 0)) * 0.5
    sharp_ratio = float(np.mean(dx > 40)) * 0.5 + float(np.mean(dy > 40)) * 0.5
    # High flat-background ratio combined with crisp high-contrast edges indicates UI/text
    return flat_ratio > 0.65 and sharp_ratio > 0.015


def collapse_rects_for_motion(rects: list[Rect], *, max_rects: int = 4) -> list[Rect]:
    """If tile coalescing yields many fragmented rects, merge into horizontal bands or full frame."""
    if len(rects) <= max_rects:
        return rects
    # Compute bounding Y span; if it covers >= 35% of the screen height, one full-width band is faster
    y0 = min(r.y for r in rects)
    y1 = max(r.y + r.height for r in rects)
    total_area = sum(r.area for r in rects)
    if total_area >= int(0.35 * FB_WIDTH * FB_HEIGHT):
        return [Rect(0, 0, FB_WIDTH, FB_HEIGHT)]
    # Otherwise merge into full-width horizontal bands covering dirty Y intervals (zero-copy RECT_JPEG!)
    intervals = sorted((r.y, r.y + r.height) for r in rects)
    merged: list[list[int]] = []
    for a, b in intervals:
        if merged and a <= merged[-1][1]:
            merged[-1][1] = max(merged[-1][1], b)
        else:
            merged.append([a, b])
    return [Rect(0, a, FB_WIDTH, b - a) for a, b in merged]


def encode_rect_jpeg(patch_rgb: np.ndarray, *, quality: int = 85, subsampling: str = "4:2:0") -> bytes:
    """Encode a native-oriented (H, W, 3) uint8 RGB patch to baseline YCbCr JPEG."""
    from PIL import Image

    img = Image.fromarray(patch_rgb, mode="RGB")
    buf = BytesIO()
    img.save(buf, "JPEG", quality=quality, subsampling=subsampling)
    return buf.getvalue()


class BufferAgeTracker:
    """Tracks per-frame dirty tile masks to compute EGL_EXT_buffer_age damage unions."""

    def __init__(self, max_history: int = 6) -> None:
        self._history: deque[np.ndarray] = deque(maxlen=max_history)

    def reset(self) -> None:
        self._history.clear()

    def damage_mask(self, curr_dirty: np.ndarray, back_age: int) -> np.ndarray:
        """Return the tile mask that must be updated on a back buffer of age `back_age`."""
        if back_age <= 0 or (back_age - 1) > len(self._history):
            return np.ones((TILE_ROWS, TILE_COLS), dtype=bool)
        union = curr_dirty.copy()
        if back_age > 1:
            hist = list(self._history)
            for prev_mask in hist[-(back_age - 1):]:
                union |= prev_mask
        return union

    def commit(self, curr_dirty: np.ndarray) -> None:
        self._history.append(curr_dirty.copy())


class PartialRefreshSession:
    """Drives TDOF V0.8 RECT_RAW / RECT_JPEG / PRESENT with buffer age & progressive refinement."""

    def __init__(
        self,
        dev: OpenTrofeoDevice,
        *,
        jpeg_quality: int = 85,
        jpeg_subsampling: str = "4:2:0",
        refine_delay_s: float = 0.5,
        mode: str = "auto",  # "auto" | "raw" | "jpeg"
    ) -> None:
        if mode not in ("auto", "raw", "jpeg"):
            raise ValueError(f"Unsupported mode: {mode}")
        self.dev = dev
        self.jpeg_quality = jpeg_quality
        self.jpeg_subsampling = jpeg_subsampling
        self.refine_delay_s = refine_delay_s
        self.mode = mode
        self.state: PresentState = dev.query_present()
        self.tracker = BufferAgeTracker()
        self._prev_rgb: np.ndarray | None = None
        self._lossy_mask = np.zeros((TILE_ROWS, TILE_COLS), dtype=bool)
        self._last_change_t = time.monotonic()

    def _choose_codec(self, rect: Rect, patch_rgb: np.ndarray, *, force_lossless: bool) -> str:
        if force_lossless or self.mode == "raw":
            return "raw"
        if self.mode == "jpeg":
            return "jpeg"
        # "auto": text/small UI patches use lossless VYUY; larger textured/moving regions use JPEG
        if is_text_like_patch(patch_rgb):
            return "raw"
        return "jpeg"

    def push_native_rgb(
        self,
        native_rgb: np.ndarray,
        *,
        vsync: bool = True,
        hold: bool = True,
        now: float | None = None,
    ) -> PushMetrics:
        """Diff `native_rgb` (1920, 544, 3) against previous frame and transmit minimal updates."""
        if native_rgb.shape != (FB_HEIGHT, FB_WIDTH, 3) or native_rgb.dtype != np.uint8:
            raise ValueError(f"Expected uint8 array of shape ({FB_HEIGHT}, {FB_WIDTH}, 3)")
        t = time.monotonic() if now is None else now
        curr_dirty = diff_tile_mask(self._prev_rgb, native_rgb)
        has_change = bool(np.any(curr_dirty))

        force_lossless = False
        if not has_change:
            # Progressive refinement: if static for refine_delay_s and lossy tiles remain, send lossless!
            if (
                self.refine_delay_s > 0
                and np.any(self._lossy_mask)
                and (t - self._last_change_t) >= self.refine_delay_s
            ):
                curr_dirty = self._lossy_mask.copy()
                force_lossless = True
            else:
                return PushMetrics(
                    skipped=True,
                    rects_raw=0,
                    rects_jpeg=0,
                    wire_bytes=0,
                    front_addr=self.state.front_addr,
                    generation=self.state.generation,
                    back_age=self.state.back_age,
                )
        else:
            self._last_change_t = t

        damage = self.tracker.damage_mask(curr_dirty, self.state.back_age)
        rects = coalesce_tiles(damage)
        if not rects:
            return PushMetrics(
                skipped=True,
                rects_raw=0,
                rects_jpeg=0,
                wire_bytes=0,
                front_addr=self.state.front_addr,
                generation=self.state.generation,
                back_age=self.state.back_age,
            )

        gen = self.state.generation
        wire_bytes = 0
        rects_raw = 0
        rects_jpeg = 0
        first = True

        # If buffer age is 0, firmware requires a full 544x1920 rect to mark the buffer complete.
        if self.state.back_age == 0:
            rects = [Rect(0, 0, FB_WIDTH, FB_HEIGHT)]

        sent_lossy = np.zeros((TILE_ROWS, TILE_COLS), dtype=bool)
        sent_lossless = np.zeros((TILE_ROWS, TILE_COLS), dtype=bool)

        for rect in rects:
            patch = native_rgb[rect.y:rect.y + rect.height, rect.x:rect.x + rect.width]
            codec = self._choose_codec(rect, patch, force_lossless=force_lossless)
            r0, r1 = rect.y // TILE_SIZE, (rect.y + rect.height + TILE_SIZE - 1) // TILE_SIZE
            c0, c1 = rect.x // TILE_SIZE, (rect.x + rect.width + TILE_SIZE - 1) // TILE_SIZE
            if codec == "jpeg":
                for sub in split_rect_for_jpeg(rect):
                    sub_patch = native_rgb[sub.y:sub.y + sub.height, sub.x:sub.x + sub.width]
                    jbytes = encode_rect_jpeg(
                        sub_patch, quality=self.jpeg_quality, subsampling=self.jpeg_subsampling
                    )
                    self.dev.send_rect_jpeg(
                        sub.x, sub.y, sub.width, sub.height, jbytes,
                        generation=gen, begin=first,
                    )
                    first = False
                    rects_jpeg += 1
                    wire_bytes += 512 + ((len(jbytes) + 511) & ~511)
                sent_lossy[r0:r1, c0:c1] = True
            else:
                vyuy = rgb_to_vyuy(patch)
                self.dev.send_rect_raw(
                    rect.x, rect.y, rect.width, rect.height, vyuy,
                    generation=gen, begin=first,
                )
                first = False
                rects_raw += 1
                wire_bytes += 512 + ((len(vyuy) + 511) & ~511)
                sent_lossless[r0:r1, c0:c1] = True

        self.state = self.dev.present(gen, vsync=vsync, hold=hold)
        wire_bytes += 512
        self.tracker.commit(curr_dirty)
        self._lossy_mask |= sent_lossy
        self._lossy_mask &= ~sent_lossless
        self._prev_rgb = native_rgb.copy()
        return PushMetrics(
            skipped=False,
            rects_raw=rects_raw,
            rects_jpeg=rects_jpeg,
            wire_bytes=wire_bytes,
            front_addr=self.state.front_addr,
            generation=self.state.generation,
            back_age=self.state.back_age,
        )
