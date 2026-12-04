"""Unit tests for V0.8 partial refresh (buffer age, tile coalescing, VYUY packing, and refinement)."""

from __future__ import annotations

import unittest
from unittest.mock import MagicMock

import numpy as np

from trofeo.framebuffer import compare_vyuy_framebuffer, rgb_to_vyuy, vyuy_to_rgb
from trofeo.open_protocol import FB_HEIGHT, FB_WIDTH, PresentState
from trofeo.partial import (
    BufferAgeTracker,
    PartialRefreshSession,
    Rect,
    TILE_COLS,
    TILE_ROWS,
    coalesce_tiles,
    diff_tile_mask,
    split_rect_for_jpeg,
)


class TestPartialRefresh(unittest.TestCase):
    def test_vyuy_roundtrip(self) -> None:
        rgb = np.zeros((16, 16, 3), dtype=np.uint8)
        rgb[:, :8] = (200, 100, 40)
        rgb[:, 8:] = (40, 180, 220)
        vyuy = rgb_to_vyuy(rgb)
        self.assertEqual(len(vyuy), 16 * 16 * 2)
        rec, _ = vyuy_to_rgb(vyuy, 16, 16)
        self.assertLessEqual(int(np.max(np.abs(rec - rgb.astype(np.int16)))), 2)
        rep = compare_vyuy_framebuffer(vyuy, vyuy, width=16, height=16)
        self.assertTrue(rep.exact)
        self.assertEqual(rep.max_rgb_error, 0)

    def test_coalesce_tiles_merges_rectangles(self) -> None:
        mask = np.zeros((TILE_ROWS, TILE_COLS), dtype=bool)
        mask[2:5, 1:4] = True
        mask[10, 8] = True  # right edge 32-px tile
        rects = coalesce_tiles(mask)
        self.assertEqual(
            rects,
            [
                Rect(64, 128, 192, 192),
                Rect(512, 640, 32, 64),
            ],
        )

    def test_buffer_age_union(self) -> None:
        tracker = BufferAgeTracker(max_history=4)
        m1 = np.zeros((TILE_ROWS, TILE_COLS), dtype=bool)
        m1[0, 0] = True
        m2 = np.zeros((TILE_ROWS, TILE_COLS), dtype=bool)
        m2[1, 1] = True
        m3 = np.zeros((TILE_ROWS, TILE_COLS), dtype=bool)
        m3[2, 2] = True

        # Age 0 always forces full screen
        self.assertTrue(np.all(tracker.damage_mask(m1, 0)))
        tracker.commit(m1)
        tracker.commit(m2)
        # Age 3 needs m1 | m2 | m3
        dmg = tracker.damage_mask(m3, 3)
        self.assertTrue(dmg[0, 0] and dmg[1, 1] and dmg[2, 2])
        self.assertEqual(int(np.count_nonzero(dmg)), 3)

    def test_split_rect_for_jpeg_respects_scratch_limit(self) -> None:
        # 448x1920 non-full-width exceeds 496 KiB -> must split into <= 496 KiB 16-aligned strips
        big = Rect(0, 0, 448, 1920)
        parts = split_rect_for_jpeg(big)
        self.assertGreater(len(parts), 1)
        self.assertEqual(sum(p.height for p in parts), 1920)
        for p in parts:
            self.assertEqual(p.width, 448)
            self.assertEqual(p.height % 16, 0)
            self.assertLessEqual(p.raw_bytes, 0x0007C000)

    def test_session_skips_static_and_refines_lossy_after_delay(self) -> None:
        dev = MagicMock()
        gen = [0]

        def fake_present(g, *, vsync=True, hold=False):
            gen[0] += 1
            age = 0 if gen[0] < 3 else 3
            return PresentState(0x200000, age, gen[0], 0x400000)

        dev.query_present.return_value = PresentState(0x200000, 0, 0, 0x400000)
        dev.present.side_effect = fake_present

        session = PartialRefreshSession(dev, mode="jpeg", refine_delay_s=0.5)
        frame = np.full((FB_HEIGHT, FB_WIDTH, 3), 80, dtype=np.uint8)
        m0 = session.push_native_rgb(frame, now=1.0)
        self.assertFalse(m0.skipped)
        self.assertEqual(m0.rects_jpeg, 1)

        # Static frame before 0.5s -> 0 USB bytes!
        m1 = session.push_native_rgb(frame, now=1.2)
        self.assertTrue(m1.skipped)
        self.assertEqual(m1.wire_bytes, 0)

        # Static frame at >= 0.5s -> progressive lossless refinement!
        m2 = session.push_native_rgb(frame, now=1.6)
        self.assertFalse(m2.skipped)
        self.assertEqual(m2.rects_raw, 1)
        self.assertEqual(m2.rects_jpeg, 0)

        # Further static frames -> 0 USB bytes again!
        m3 = session.push_native_rgb(frame, now=2.5)
        self.assertTrue(m3.skipped)
        self.assertEqual(m3.wire_bytes, 0)

    def test_three_thread_pipeline_static_and_motion(self) -> None:
        from trofeo.pipeline import PartialStreamPipeline

        dev = MagicMock()
        gen = [0]

        def fake_present(g, *, vsync=True, hold=False):
            gen[0] += 1
            age = 0 if gen[0] < 3 else 3
            return PresentState(0x200000, age, gen[0], 0x400000)

        dev.query_present.return_value = PresentState(0x200000, 0, 0, 0x400000)
        dev.present.side_effect = fake_present

        f0 = np.full((FB_HEIGHT, FB_WIDTH, 3), 40, dtype=np.uint8)
        f1 = f0.copy()
        f1[64:128, 64:128] = (200, 120, 60)

        # 1st frame full, 2nd frame static (skipped), 3rd frame changed, 4th frame static at +0.6s
        items = [
            (f0, True, 0.0),
            (f0, True, 0.1),
            (f1, True, 0.2),
            (f1, True, 0.9),
        ]
        pipe = PartialStreamPipeline(dev, mode="auto", refine_delay_s=0.5, vsync=False)
        st = pipe.run_source(items, drop_old=False)
        self.assertEqual(st.frames_captured, 4)
        # Frame 0 (full JPEG), frame 1 (static skipped), frame 2 (motion rect),
        # frame 3 (static after >=0.5s -> progressive lossless refinement!)
        self.assertEqual(st.frames_presented, 3)
        self.assertEqual(st.frames_skipped, 1)
        self.assertEqual(st.refinements, 1)
        self.assertGreater(st.wire_bytes, 0)


if __name__ == "__main__":
    unittest.main()
