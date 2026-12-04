"""Bit-exact Python reference renderer mirroring firmware/src/dashboard.c (V0.9 C1/C2)."""

from __future__ import annotations

from dataclasses import dataclass, field
import numpy as np

from .open_protocol import FB_HEIGHT, FB_WIDTH, WidgetUpdate

DISP_VISIBLE_WIDTH = 1920
DISP_VISIBLE_HEIGHT = 462
DASH_MAX_CARDS = 4
DASH_CHART_SAMPLES = 64


def vyuy_word(y: int, u: int, v: int) -> int:
    return (v & 0xFF) | ((y & 0xFF) << 8) | ((u & 0xFF) << 16) | ((y & 0xFF) << 24)


COL_BG = vyuy_word(26, 136, 121)
COL_CARD = vyuy_word(44, 141, 118)
COL_BORDER = vyuy_word(66, 144, 116)
COL_TRACK = vyuy_word(56, 140, 118)
COL_TEXT = vyuy_word(223, 138, 121)
COL_MUTED = vyuy_word(142, 138, 122)

STATUS_COLORS = (
    vyuy_word(110, 134, 124),
    vyuy_word(168, 108, 76),
    vyuy_word(189, 62, 165),
    vyuy_word(118, 104, 212),
)

ACCENT_COLORS = (
    vyuy_word(185, 136, 85),
    vyuy_word(176, 112, 84),
    vyuy_word(192, 68, 158),
    vyuy_word(138, 104, 192),
    vyuy_word(156, 166, 96),
    vyuy_word(132, 168, 156),
)

LAYOUT_4CARD = (
    (16, 18, 460, 426),
    (492, 18, 460, 426),
    (968, 18, 460, 426),
    (1444, 18, 460, 426),
)

LAYOUT_2WIDE2 = (
    (16, 18, 620, 426),
    (652, 18, 620, 426),
    (1288, 18, 296, 426),
    (1600, 18, 296, 426),
)

GLYPH_CHARS = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ.%/:+-_ "
GLYPH_ROWS = (
    (14, 17, 19, 21, 25, 17, 14),  # 0
    (4, 12, 4, 4, 4, 4, 14),       # 1
    (14, 17, 1, 2, 4, 8, 31),      # 2
    (30, 1, 1, 14, 1, 1, 30),      # 3
    (2, 6, 10, 18, 31, 2, 2),      # 4
    (31, 16, 16, 30, 1, 1, 30),    # 5
    (14, 16, 16, 30, 17, 17, 14),  # 6
    (31, 1, 2, 4, 8, 8, 8),        # 7
    (14, 17, 17, 14, 17, 17, 14),  # 8
    (14, 17, 17, 15, 1, 1, 14),    # 9
    (14, 17, 17, 31, 17, 17, 17),  # A
    (30, 17, 17, 30, 17, 17, 30),  # B
    (14, 17, 16, 16, 16, 17, 14),  # C
    (30, 17, 17, 17, 17, 17, 30),  # D
    (31, 16, 16, 30, 16, 16, 31),  # E
    (31, 16, 16, 30, 16, 16, 16),  # F
    (14, 17, 16, 23, 17, 17, 15),  # G
    (17, 17, 17, 31, 17, 17, 17),  # H
    (14, 4, 4, 4, 4, 4, 14),       # I
    (7, 2, 2, 2, 2, 18, 12),       # J
    (17, 18, 20, 24, 20, 18, 17),  # K
    (16, 16, 16, 16, 16, 16, 31),  # L
    (17, 27, 21, 21, 17, 17, 17),  # M
    (17, 25, 21, 19, 17, 17, 17),  # N
    (14, 17, 17, 17, 17, 17, 14),  # O
    (30, 17, 17, 30, 16, 16, 16),  # P
    (14, 17, 17, 17, 21, 18, 13),  # Q
    (30, 17, 17, 30, 20, 18, 17),  # R
    (15, 16, 16, 14, 1, 1, 30),    # S
    (31, 4, 4, 4, 4, 4, 4),        # T
    (17, 17, 17, 17, 17, 17, 14),  # U
    (17, 17, 17, 17, 17, 10, 4),   # V
    (17, 17, 17, 21, 21, 27, 17),  # W
    (17, 17, 10, 4, 10, 17, 17),   # X
    (17, 17, 10, 4, 4, 4, 4),      # Y
    (31, 1, 2, 4, 8, 16, 31),      # Z
    (0, 0, 0, 0, 0, 12, 12),       # .
    (25, 25, 2, 4, 8, 19, 19),     # %
    (1, 2, 2, 4, 8, 8, 16),        # /
    (0, 12, 12, 0, 12, 12, 0),     # :
    (0, 4, 4, 31, 4, 4, 0),        # +
    (0, 0, 0, 31, 0, 0, 0),        # -
    (0, 0, 0, 0, 0, 0, 31),        # _
    (0, 0, 0, 0, 0, 0, 0),         # space
)
GLYPH_MAP = {ch: rows for ch, rows in zip(GLYPH_CHARS, GLYPH_ROWS)}


@dataclass
class CardState:
    title: str
    value: str = "--"
    progress_pm: int = 0
    status: int = 1
    accent: int = 0
    samples: list[int] = field(default_factory=lambda: [0] * DASH_CHART_SAMPLES)
    sample_head: int = 0
    sample_count: int = 0


class DashboardReferenceRenderer:
    """Mirrors firmware/src/dashboard.c bit-for-bit to verify READ_MEM framebuffers."""

    def __init__(self) -> None:
        self.layout: int = 0
        self.cards: list[CardState] = [
            CardState(title=t, accent=i)
            for i, t in enumerate(("CPU", "MEMORY", "NETWORK", "TEMP"))
        ]

    def select_layout(self, layout_id: int) -> None:
        if layout_id not in (0, 1, 2):
            raise ValueError(f"Unsupported layout_id: {layout_id}")
        self.layout = layout_id

    def apply(self, items: list[WidgetUpdate] | tuple[WidgetUpdate, ...]) -> None:
        for it in items:
            card = self.cards[it.widget_id]
            if it.title is not None:
                card.title = it.title[:15]
            if it.value is not None:
                card.value = it.value[:23]
            if it.progress_pm is not None:
                card.progress_pm = max(0, min(1000, it.progress_pm))
            if it.chart_sample is not None:
                card.samples[card.sample_head] = max(0, min(1000, it.chart_sample))
                card.sample_head = (card.sample_head + 1) % DASH_CHART_SAMPLES
                if card.sample_count < DASH_CHART_SAMPLES:
                    card.sample_count += 1
            if it.status is not None:
                card.status = it.status & 3
            if it.accent is not None:
                card.accent = it.accent % 6

    @staticmethod
    def _fill_rect(fb_words: np.ndarray, lx: int, ly: int, lw: int, lh: int, word: int) -> None:
        if lx >= DISP_VISIBLE_WIDTH or ly >= DISP_VISIBLE_HEIGHT or lw <= 0 or lh <= 0:
            return
        lw = min(lw, DISP_VISIBLE_WIDTH - lx)
        y0 = ly & ~1
        y1 = min(DISP_VISIBLE_HEIGHT, (ly + lh + 1) & ~1)
        if y0 >= y1:
            return
        col_start = y0 >> 1
        col_end = y1 >> 1
        row_start = DISP_VISIBLE_WIDTH - lx - lw
        row_end = DISP_VISIBLE_WIDTH - lx
        fb_words[row_start:row_end, col_start:col_end] = word

    def _draw_text(self, fb_words: np.ndarray, lx: int, ly: int, scale: int, max_w: int,
                   color: int, text: str) -> None:
        cursor = lx
        limit = lx + max_w
        for ch in text:
            if cursor + 5 * scale > limit:
                break
            rows = GLYPH_MAP.get(ch.upper())
            if rows is not None:
                for r, bits in enumerate(rows):
                    if not bits:
                        continue
                    for c in range(5):
                        if bits & (16 >> c):
                            self._fill_rect(fb_words, cursor + c * scale, ly + r * scale,
                                            scale, scale, color)
            cursor += 6 * scale

    def _draw_card(self, fb_words: np.ndarray, box: tuple[int, int, int, int], card: CardState) -> None:
        bx, by, bw, bh = box
        accent = ACCENT_COLORS[card.accent % 6]
        lamp = STATUS_COLORS[card.status & 3]

        self._fill_rect(fb_words, bx, by, bw, bh, COL_BORDER)
        self._fill_rect(fb_words, bx + 2, by + 2, bw - 4, bh - 4, COL_CARD)
        self._fill_rect(fb_words, bx + 2, by + 2, bw - 4, 6, accent)
        self._fill_rect(fb_words, bx + bw - 44, by + 24, 20, 20, lamp)
        self._draw_text(fb_words, bx + 24, by + 24, 4, bw - 80, COL_TEXT, card.title)
        val_scale = 6 if bw >= 360 else 4
        self._draw_text(fb_words, bx + 24, by + 84, val_scale, bw - 48, accent, card.value)

        bar_x, bar_y, bar_w, bar_h = bx + 24, by + 160, bw - 48, 22
        self._fill_rect(fb_words, bar_x, bar_y, bar_w, bar_h, COL_TRACK)
        fill_w = (bar_w * min(1000, card.progress_pm)) // 1000
        if fill_w > 0:
            self._fill_rect(fb_words, bar_x, bar_y, fill_w, bar_h, accent)

        cx, cy, cw, ch = bx + 24, by + 204, bw - 48, 196
        self._fill_rect(fb_words, cx, cy, cw, ch, COL_BG)
        self._fill_rect(fb_words, cx, cy + (ch >> 1), cw, 2, COL_TRACK)

        count = card.sample_count
        if count > 0:
            oldest = (card.sample_head + DASH_CHART_SAMPLES - count) % DASH_CHART_SAMPLES
            prev_y = 0
            for i in range(count):
                s = min(1000, card.samples[(oldest + i) % DASH_CHART_SAMPLES])
                px = cx + (i * cw) // DASH_CHART_SAMPLES
                next_px = cx + ((i + 1) * cw) // DASH_CHART_SAMPLES
                seg_w = (next_px - px) if next_px > px else 2
                py = (cy + ch - 8 - ((ch - 16) * s) // 1000) & ~1
                if i == 0:
                    self._fill_rect(fb_words, px, py, seg_w, 4, accent)
                else:
                    y_lo = min(py, prev_y)
                    y_hi = max(py, prev_y)
                    self._fill_rect(fb_words, px, y_lo, 4, (y_hi - y_lo) + 4, accent)
                    if seg_w > 4:
                        self._fill_rect(fb_words, px + 4, py, seg_w - 4, 4, accent)
                prev_y = py

    def render_vyuy(self) -> bytes:
        fb_words = np.full((FB_HEIGHT, FB_WIDTH // 2), COL_BG, dtype="<u4")
        boxes = LAYOUT_2WIDE2 if self.layout == 2 else LAYOUT_4CARD
        for box, card in zip(boxes, self.cards):
            self._draw_card(fb_words, box, card)
        return fb_words.tobytes()
