"""Three-thread capture -> diff/encode -> USB send streaming pipeline (Phase 2 B4)."""

from __future__ import annotations

from dataclasses import dataclass
import queue
import threading
import time
from typing import Callable, Iterable

import numpy as np

from .framebuffer import rgb_to_vyuy
from .open_protocol import FB_HEIGHT, FB_WIDTH, OpenTrofeoDevice, PresentState
from .partial import (
    BufferAgeTracker,
    Rect,
    TILE_COLS,
    TILE_ROWS,
    TILE_SIZE,
    coalesce_tiles,
    collapse_rects_for_motion,
    diff_tile_mask,
    encode_rect_jpeg,
    is_text_like_patch,
    split_rect_for_jpeg,
)


@dataclass(frozen=True)
class EncodedRect:
    rect: Rect
    codec: str  # "raw" | "jpeg"
    payload: bytes


@dataclass(frozen=True)
class EncodedBatch:
    rects: tuple[EncodedRect, ...]
    curr_dirty: np.ndarray
    wire_bytes: int
    expected_age: int
    is_full: bool


@dataclass
class PipelineStats:
    frames_captured: int = 0
    frames_presented: int = 0
    frames_skipped: int = 0
    refinements: int = 0
    rects_raw: int = 0
    rects_jpeg: int = 0
    wire_bytes: int = 0
    elapsed_s: float = 0.0
    last_front_addr: int = 0
    last_generation: int = 0


def _put_drop_oldest(q: queue.Queue, item) -> None:
    while True:
        try:
            q.put(item, timeout=0.05)
            return
        except queue.Full:
            try:
                q.get_nowait()
            except queue.Empty:
                pass


def _put_unless_stopped(q: queue.Queue, item, stop_evt: threading.Event) -> bool:
    """Blocking put that gives up once the pipeline is stopping (a dead consumer
    would otherwise leave the producer waiting forever)."""
    while True:
        try:
            q.put(item, timeout=0.1)
            return True
        except queue.Full:
            if stop_evt.is_set():
                return False


def _get_unless_stopped(q: queue.Queue, stop_evt: threading.Event, sentinel):
    while True:
        try:
            return q.get(timeout=0.1)
        except queue.Empty:
            if stop_evt.is_set():
                return sentinel


class PartialStreamPipeline:
    """3-thread pipeline: Thread 1 captures, Thread 2 diffs & encodes, Thread 3 sends over USB."""

    def __init__(
        self,
        dev: OpenTrofeoDevice,
        *,
        jpeg_quality: int = 85,
        jpeg_subsampling: str = "4:2:0",
        refine_delay_s: float = 0.5,
        mode: str = "auto",
        vsync: bool = True,
        hold: bool = True,
        queue_depth: int = 2,
    ) -> None:
        if mode not in ("auto", "raw", "jpeg"):
            raise ValueError(f"Unsupported partial mode: {mode}")
        self.dev = dev
        self.jpeg_quality = jpeg_quality
        self.jpeg_subsampling = jpeg_subsampling
        self.refine_delay_s = refine_delay_s
        self.mode = mode
        self.vsync = vsync
        self.hold = hold
        self.queue_depth = max(1, queue_depth)

    def _choose_codec(self, patch_rgb: np.ndarray, *, force_lossless: bool) -> str:
        if force_lossless or self.mode == "raw":
            return "raw"
        if self.mode == "jpeg":
            return "jpeg"
        return "raw" if is_text_like_patch(patch_rgb) else "jpeg"

    def run_source(
        self,
        source: Iterable[tuple[np.ndarray | None, bool, float]],
        *,
        drop_old: bool = False,
        on_report: Callable[[PipelineStats], None] | None = None,
    ) -> PipelineStats:
        """Stream frames from an iterable of (native_rgb_or_None, changed_hint, timestamp)."""
        initial_state: PresentState = self.dev.query_present()
        stats = PipelineStats(
            last_front_addr=initial_state.front_addr,
            last_generation=initial_state.generation,
        )

        cap_q: queue.Queue = queue.Queue(maxsize=self.queue_depth)
        tx_q: queue.Queue = queue.Queue(maxsize=self.queue_depth)
        stop_evt = threading.Event()
        errors: list[BaseException] = []
        sentinel = object()

        # Predict 3-buffer round-robin age cleanly in Thread 2; Thread 3 verifies against device!
        state_lock = threading.Lock()
        shared = {"state": initial_state, "resync": False}

        def capture_worker() -> None:
            try:
                for item in source:
                    if stop_evt.is_set():
                        break
                    stats.frames_captured += 1
                    if drop_old:
                        _put_drop_oldest(cap_q, item)
                    else:
                        _put_unless_stopped(cap_q, item, stop_evt)
            except BaseException as exc:
                errors.append(exc)
                stop_evt.set()
            finally:
                _put_unless_stopped(cap_q, sentinel, stop_evt)

        def encode_worker() -> None:
            tracker = BufferAgeTracker(max_history=8)
            prev_rgb: np.ndarray | None = None
            lossy_mask = np.zeros((TILE_ROWS, TILE_COLS), dtype=bool)
            last_change_t = time.monotonic()
            # Predict how many frames are needed before all 3 buffers hold valid VYUY
            init_age = initial_state.back_age
            warm_frames = 0 if init_age > 0 else 0
            predicted_age = init_age
            frames_encoded = 0

            try:
                while not stop_evt.is_set():
                    item = _get_unless_stopped(cap_q, stop_evt, sentinel)
                    if item is sentinel:
                        break
                    native_rgb, changed_hint, ts = item
                    with state_lock:
                        if shared["resync"]:
                            predicted_age = shared["state"].back_age
                            shared["resync"] = False

                    if native_rgb is None:
                        stats.frames_skipped += 1
                        continue

                    if changed_hint or prev_rgb is None:
                        curr_dirty = diff_tile_mask(prev_rgb, native_rgb)
                    else:
                        curr_dirty = np.zeros((TILE_ROWS, TILE_COLS), dtype=bool)

                    has_change = bool(np.any(curr_dirty))
                    force_lossless = False
                    if not has_change:
                        if (
                            self.refine_delay_s > 0
                            and np.any(lossy_mask)
                            and (ts - last_change_t) >= self.refine_delay_s
                        ):
                            curr_dirty = lossy_mask.copy()
                            force_lossless = True
                            stats.refinements += 1
                        else:
                            stats.frames_skipped += 1
                            continue
                    else:
                        last_change_t = ts

                    # During cold start (initial age == 0), first 3 frames each hit an age-0 buffer
                    if frames_encoded < 3 and init_age == 0:
                        use_age = 0
                    else:
                        use_age = 3 if predicted_age == 0 and frames_encoded >= 3 else predicted_age

                    damage = tracker.damage_mask(curr_dirty, use_age)
                    rects = [Rect(0, 0, FB_WIDTH, FB_HEIGHT)] if use_age == 0 else coalesce_tiles(damage)
                    if not rects:
                        stats.frames_skipped += 1
                        continue
                    total_dirty_area = sum(r.area for r in rects)
                    large_motion = (not force_lossless) and (self.mode != "raw") and (
                        total_dirty_area >= int(0.35 * FB_WIDTH * FB_HEIGHT)
                    )
                    if large_motion:
                        rects = [Rect(0, 0, FB_WIDTH, FB_HEIGHT)]
                    elif not force_lossless and self.mode != "raw":
                        rects = collapse_rects_for_motion(rects, max_rects=4)

                    encoded: list[EncodedRect] = []
                    wire = 512  # PRESENT command packet
                    sent_lossy = np.zeros((TILE_ROWS, TILE_COLS), dtype=bool)
                    sent_lossless = np.zeros((TILE_ROWS, TILE_COLS), dtype=bool)

                    for rect in rects:
                        patch = native_rgb[rect.y:rect.y + rect.height, rect.x:rect.x + rect.width]
                        codec = "jpeg" if large_motion else self._choose_codec(patch, force_lossless=force_lossless)
                        r0, r1 = rect.y // TILE_SIZE, (rect.y + rect.height + TILE_SIZE - 1) // TILE_SIZE
                        c0, c1 = rect.x // TILE_SIZE, (rect.x + rect.width + TILE_SIZE - 1) // TILE_SIZE
                        if codec == "jpeg":
                            for sub in split_rect_for_jpeg(rect):
                                sub_patch = native_rgb[sub.y:sub.y + sub.height, sub.x:sub.x + sub.width]
                                jbytes = encode_rect_jpeg(
                                    sub_patch,
                                    quality=self.jpeg_quality,
                                    subsampling=self.jpeg_subsampling,
                                )
                                encoded.append(EncodedRect(sub, "jpeg", jbytes))
                                wire += 512 + ((len(jbytes) + 511) & ~511)
                            sent_lossy[r0:r1, c0:c1] = True
                        else:
                            vyuy = rgb_to_vyuy(patch)
                            encoded.append(EncodedRect(rect, "raw", vyuy))
                            wire += 512 + ((len(vyuy) + 511) & ~511)
                            sent_lossless[r0:r1, c0:c1] = True

                    batch = EncodedBatch(
                        rects=tuple(encoded),
                        curr_dirty=curr_dirty,
                        wire_bytes=wire,
                        expected_age=use_age,
                        is_full=(use_age == 0),
                    )
                    if not _put_unless_stopped(tx_q, batch, stop_evt):
                        break
                    tracker.commit(curr_dirty)
                    lossy_mask |= sent_lossy
                    lossy_mask &= ~sent_lossless
                    prev_rgb = native_rgb
                    frames_encoded += 1
                    if frames_encoded >= 3:
                        predicted_age = 3
            except BaseException as exc:
                errors.append(exc)
                stop_evt.set()
            finally:
                _put_unless_stopped(tx_q, sentinel, stop_evt)

        def send_worker() -> None:
            state = initial_state
            last_report = time.perf_counter()
            try:
                while not stop_evt.is_set():
                    batch = _get_unless_stopped(tx_q, stop_evt, sentinel)
                    if batch is sentinel:
                        break
                    # If device unexpectedly has age==0 while batch wasn't full, flag resync and skip
                    if state.back_age == 0 and not batch.is_full:
                        with state_lock:
                            shared["state"] = state
                            shared["resync"] = True
                        continue

                    gen = state.generation
                    first = True
                    for item in batch.rects:
                        r = item.rect
                        if item.codec == "jpeg":
                            self.dev.send_rect_jpeg(
                                r.x, r.y, r.width, r.height, item.payload,
                                generation=gen, begin=first,
                            )
                            stats.rects_jpeg += 1
                        else:
                            self.dev.send_rect_raw(
                                r.x, r.y, r.width, r.height, item.payload,
                                generation=gen, begin=first,
                            )
                            stats.rects_raw += 1
                        first = False

                    state = self.dev.present(gen, vsync=self.vsync, hold=self.hold)
                    stats.frames_presented += 1
                    stats.wire_bytes += batch.wire_bytes
                    stats.last_front_addr = state.front_addr
                    stats.last_generation = state.generation

                    if on_report is not None:
                        now = time.perf_counter()
                        if now - last_report >= 2.0:
                            stats.elapsed_s = now - t0
                            on_report(stats)
                            last_report = now
            except BaseException as exc:
                errors.append(exc)
                stop_evt.set()

        t0 = time.perf_counter()
        t_cap = threading.Thread(target=capture_worker, name="trofeo-cap", daemon=True)
        t_enc = threading.Thread(target=encode_worker, name="trofeo-enc", daemon=True)
        t_tx = threading.Thread(target=send_worker, name="trofeo-tx", daemon=True)
        t_cap.start()
        t_enc.start()
        t_tx.start()
        t_cap.join()
        t_enc.join()
        t_tx.join()
        stats.elapsed_s = max(1e-6, time.perf_counter() - t0)
        if errors:
            raise errors[0]
        return stats
