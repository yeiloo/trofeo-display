#include "dashboard.h"
#include "display.h"
#include "profile.h"

/* Precomputed BT.601 packed VYUY words: byte0=V, byte1=Y, byte2=U, byte3=Y (LE u32). */
#define VYUY_WORD(y, u, v) \
    ((uint32_t)(v) | ((uint32_t)(y) << 8) | ((uint32_t)(u) << 16) | ((uint32_t)(y) << 24))

/* Dark slate dashboard palette (identical constants in host/trofeo/dashboard_ref.py). */
#define COL_BG         VYUY_WORD(26u, 136u, 121u)  /* #141B27 */
#define COL_CARD       VYUY_WORD(44u, 141u, 118u)  /* #202D44 */
#define COL_BORDER     VYUY_WORD(66u, 144u, 116u)  /* #354866 */
#define COL_TRACK      VYUY_WORD(56u, 140u, 118u)  /* #2B3B55 */
#define COL_TEXT       VYUY_WORD(223u, 138u, 121u) /* #D4E2F5 */
#define COL_MUTED      VYUY_WORD(142u, 138u, 122u) /* #8293AB */

/* Status lamps: muted, ok (green), warn (amber), crit (red). */
static const uint32_t g_status_colors[4] = {
    VYUY_WORD(110u, 134u, 124u), /* 0: muted */
    VYUY_WORD(168u, 108u, 76u),  /* 1: ok green */
    VYUY_WORD(189u, 62u, 165u),  /* 2: warn amber */
    VYUY_WORD(118u, 104u, 212u), /* 3: crit red */
};

/* Card accents: cyan, emerald, amber, coral, sky, violet. */
static const uint32_t g_accent_colors[6] = {
    VYUY_WORD(185u, 136u, 85u),  /* 0: cyan */
    VYUY_WORD(176u, 112u, 84u),  /* 1: emerald */
    VYUY_WORD(192u, 68u, 158u),  /* 2: amber */
    VYUY_WORD(138u, 104u, 192u), /* 3: coral */
    VYUY_WORD(156u, 166u, 96u),  /* 4: sky */
    VYUY_WORD(132u, 168u, 156u), /* 5: violet */
};

typedef struct {
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
} card_box_t;

static const card_box_t g_layout_4card[DASH_MAX_CARDS] = {
    { 16u, 18u, 460u, 426u },
    { 492u, 18u, 460u, 426u },
    { 968u, 18u, 460u, 426u },
    { 1444u, 18u, 460u, 426u },
};

static const card_box_t g_layout_2wide2[DASH_MAX_CARDS] = {
    { 16u, 18u, 620u, 426u },
    { 652u, 18u, 620u, 426u },
    { 1288u, 18u, 296u, 426u },
    { 1600u, 18u, 296u, 426u },
};

typedef struct {
    char title[16];
    char value[24];
    uint16_t progress_pm;
    uint8_t status;
    uint8_t accent;
    uint16_t samples[DASH_CHART_SAMPLES];
    uint8_t sample_head;
    uint8_t sample_count;
} dash_card_t;

static uint32_t g_layout = DASH_LAYOUT_NONE;
static uint8_t g_dirty[DISP_FB_COUNT];
static dash_card_t g_cards[DASH_MAX_CARDS];

/* Compact 5x7 uppercase/numeric/symbol bitmap font (identical in dashboard_ref.py). */
static const char g_glyph_chars[] =
    "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ.%/:+-_ ";

static const uint8_t g_glyph_rows[][7] = {
    {14, 17, 19, 21, 25, 17, 14}, /* 0 */
    {4, 12, 4, 4, 4, 4, 14},      /* 1 */
    {14, 17, 1, 2, 4, 8, 31},     /* 2 */
    {30, 1, 1, 14, 1, 1, 30},     /* 3 */
    {2, 6, 10, 18, 31, 2, 2},     /* 4 */
    {31, 16, 16, 30, 1, 1, 30},   /* 5 */
    {14, 16, 16, 30, 17, 17, 14}, /* 6 */
    {31, 1, 2, 4, 8, 8, 8},       /* 7 */
    {14, 17, 17, 14, 17, 17, 14}, /* 8 */
    {14, 17, 17, 15, 1, 1, 14},   /* 9 */
    {14, 17, 17, 31, 17, 17, 17}, /* A */
    {30, 17, 17, 30, 17, 17, 30}, /* B */
    {14, 17, 16, 16, 16, 17, 14}, /* C */
    {30, 17, 17, 17, 17, 17, 30}, /* D */
    {31, 16, 16, 30, 16, 16, 31}, /* E */
    {31, 16, 16, 30, 16, 16, 16}, /* F */
    {14, 17, 16, 23, 17, 17, 15}, /* G */
    {17, 17, 17, 31, 17, 17, 17}, /* H */
    {14, 4, 4, 4, 4, 4, 14},      /* I */
    {7, 2, 2, 2, 2, 18, 12},      /* J */
    {17, 18, 20, 24, 20, 18, 17}, /* K */
    {16, 16, 16, 16, 16, 16, 31}, /* L */
    {17, 27, 21, 21, 17, 17, 17}, /* M */
    {17, 25, 21, 19, 17, 17, 17}, /* N */
    {14, 17, 17, 17, 17, 17, 14}, /* O */
    {30, 17, 17, 30, 16, 16, 16}, /* P */
    {14, 17, 17, 17, 21, 18, 13}, /* Q */
    {30, 17, 17, 30, 20, 18, 17}, /* R */
    {15, 16, 16, 14, 1, 1, 30},   /* S */
    {31, 4, 4, 4, 4, 4, 4},       /* T */
    {17, 17, 17, 17, 17, 17, 14}, /* U */
    {17, 17, 17, 17, 17, 10, 4},  /* V */
    {17, 17, 17, 21, 21, 27, 17}, /* W */
    {17, 17, 10, 4, 10, 17, 17},  /* X */
    {17, 17, 10, 4, 4, 4, 4},     /* Y */
    {31, 1, 2, 4, 8, 16, 31},     /* Z */
    {0, 0, 0, 0, 0, 12, 12},      /* . */
    {25, 25, 2, 4, 8, 19, 19},    /* % */
    {1, 2, 2, 4, 8, 8, 16},       /* / */
    {0, 12, 12, 0, 12, 12, 0},    /* : */
    {0, 4, 4, 31, 4, 4, 0},       /* + */
    {0, 0, 0, 31, 0, 0, 0},       /* - */
    {0, 0, 0, 0, 0, 0, 31},       /* _ */
    {0, 0, 0, 0, 0, 0, 0},        /* space */
};

static void copy_cstr(char *dst, const char *src, uint32_t max_len) {
    uint32_t i = 0u;
    for (; i + 1u < max_len && src[i] != '\0'; ++i) {
        dst[i] = src[i];
    }
    for (; i < max_len; ++i) {
        dst[i] = '\0';
    }
}

/* Fill an upright landscape rectangle into VYUY framebuffer.
 * top and height are rounded to even pixels so every write is an aligned 32-bit VYUY pair.
 */
static void vyuy_fill_rect(uint32_t *fb_words, uint32_t lx, uint32_t ly,
                           uint32_t lw, uint32_t lh, uint32_t vyuy_word) {
    if (lx >= DISP_VISIBLE_WIDTH || ly >= DISP_VISIBLE_HEIGHT || !lw || !lh) {
        return;
    }
    if (lw > DISP_VISIBLE_WIDTH - lx) {
        lw = DISP_VISIBLE_WIDTH - lx;
    }
    uint32_t y0 = ly & ~1u;
    uint32_t y1 = (ly + lh + 1u) & ~1u;
    if (y1 > DISP_VISIBLE_HEIGHT) {
        y1 = DISP_VISIBLE_HEIGHT;
    }
    if (y0 >= y1) {
        return;
    }
    uint32_t col_start = y0 >> 1;
    uint32_t col_count = (y1 - y0) >> 1;
    uint32_t stride_words = DISP_FB_WIDTH >> 1; /* 272 words/row */
    uint32_t row_start = DISP_VISIBLE_WIDTH - lx - lw;
    uint32_t row_end = DISP_VISIBLE_WIDTH - lx;
    for (uint32_t r = row_start; r < row_end; ++r) {
        uint32_t *dst = fb_words + r * stride_words + col_start;
        for (uint32_t c = 0u; c < col_count; ++c) {
            dst[c] = vyuy_word;
        }
        if ((r & 31u) == 0u) {
            (void)profile_now();
        }
    }
}

static void vyuy_fill_screen(uint32_t *fb_words, uint32_t vyuy_word) {
    uint32_t total_words = DISP_FB_BYTES >> 2;
    for (uint32_t i = 0u; i < total_words; ++i) {
        fb_words[i] = vyuy_word;
        if ((i & 0x3fffu) == 0u) {
            (void)profile_now();
        }
    }
}

static int find_glyph(char ch) {
    if (ch >= 'a' && ch <= 'z') {
        ch = (char)(ch - 'a' + 'A');
    }
    for (int i = 0; g_glyph_chars[i] != '\0'; ++i) {
        if (g_glyph_chars[i] == ch) {
            return i;
        }
    }
    return -1;
}

static void vyuy_draw_text(uint32_t *fb_words, uint32_t lx, uint32_t ly,
                           uint32_t scale, uint32_t max_w, uint32_t color, const char *text) {
    uint32_t cursor = lx;
    uint32_t limit = lx + max_w;
    for (uint32_t i = 0u; text[i] != '\0'; ++i) {
        if (cursor + 5u * scale > limit) {
            break;
        }
        int g = find_glyph(text[i]);
        if (g >= 0) {
            for (uint32_t row = 0u; row < 7u; ++row) {
                uint8_t bits = g_glyph_rows[g][row];
                if (!bits) {
                    continue;
                }
                for (uint32_t col = 0u; col < 5u; ++col) {
                    if (bits & (16u >> col)) {
                        vyuy_fill_rect(fb_words, cursor + col * scale, ly + row * scale,
                                       scale, scale, color);
                    }
                }
            }
        }
        cursor += 6u * scale;
    }
}

static void draw_card(uint32_t *fb_words, const card_box_t *box, const dash_card_t *card) {
    uint32_t accent = g_accent_colors[card->accent % 6u];
    uint32_t lamp = g_status_colors[card->status & 3u];

    /* Outer border + card body */
    vyuy_fill_rect(fb_words, box->x, box->y, box->w, box->h, COL_BORDER);
    vyuy_fill_rect(fb_words, box->x + 2u, box->y + 2u, box->w - 4u, box->h - 4u, COL_CARD);
    /* Top accent bar */
    vyuy_fill_rect(fb_words, box->x + 2u, box->y + 2u, box->w - 4u, 6u, accent);

    /* Status lamp (top-right) */
    uint32_t lamp_x = box->x + box->w - 44u;
    uint32_t lamp_y = box->y + 24u;
    vyuy_fill_rect(fb_words, lamp_x, lamp_y, 20u, 20u, lamp);

    /* Title text (scale 4 -> 20x28 px per glyph) */
    vyuy_draw_text(fb_words, box->x + 24u, box->y + 24u, 4u, box->w - 80u, COL_TEXT, card->title);

    /* Large value + unit text (scale 6 -> 30x42 px per glyph; scale 4 on narrow cards) */
    uint32_t val_scale = box->w >= 360u ? 6u : 4u;
    vyuy_draw_text(fb_words, box->x + 24u, box->y + 84u, val_scale, box->w - 48u, accent, card->value);

    /* Horizontal progress bar (y + 160, height 22) */
    uint32_t bar_x = box->x + 24u;
    uint32_t bar_y = box->y + 160u;
    uint32_t bar_w = box->w - 48u;
    uint32_t bar_h = 22u;
    vyuy_fill_rect(fb_words, bar_x, bar_y, bar_w, bar_h, COL_TRACK);
    uint32_t pm = card->progress_pm > 1000u ? 1000u : card->progress_pm;
    uint32_t fill_w = (bar_w * pm) / 1000u;
    if (fill_w > 0u) {
        vyuy_fill_rect(fb_words, bar_x, bar_y, fill_w, bar_h, accent);
    }

    /* Sparkline chart region (y + 204, height 196) */
    uint32_t cx = box->x + 24u;
    uint32_t cy = box->y + 204u;
    uint32_t cw = box->w - 48u;
    uint32_t ch = 196u;
    vyuy_fill_rect(fb_words, cx, cy, cw, ch, COL_BG);
    /* Midline guide */
    vyuy_fill_rect(fb_words, cx, cy + (ch >> 1), cw, 2u, COL_TRACK);

    uint32_t count = card->sample_count;
    if (count > 0u) {
        uint32_t oldest = (card->sample_head + DASH_CHART_SAMPLES - count) % DASH_CHART_SAMPLES;
        uint32_t step_num = cw;
        uint32_t prev_y = 0u;
        for (uint32_t i = 0u; i < count; ++i) {
            uint32_t s = card->samples[(oldest + i) % DASH_CHART_SAMPLES];
            if (s > 1000u) {
                s = 1000u;
            }
            uint32_t px = cx + (i * step_num) / DASH_CHART_SAMPLES;
            uint32_t next_px = cx + ((i + 1u) * step_num) / DASH_CHART_SAMPLES;
            uint32_t seg_w = next_px > px ? (next_px - px) : 2u;
            uint32_t py = cy + ch - 8u - ((ch - 16u) * s) / 1000u;
            py &= ~1u;
            if (i == 0u) {
                vyuy_fill_rect(fb_words, px, py, seg_w, 4u, accent);
            } else {
                uint32_t y_lo = py < prev_y ? py : prev_y;
                uint32_t y_hi = py > prev_y ? py : prev_y;
                uint32_t vert_h = (y_hi - y_lo) + 4u;
                vyuy_fill_rect(fb_words, px, y_lo, 4u, vert_h, accent);
                if (seg_w > 4u) {
                    vyuy_fill_rect(fb_words, px + 4u, py, seg_w - 4u, 4u, accent);
                }
            }
            prev_y = py;
        }
    }
}

void dashboard_init(void) {
    static const char *defaults[DASH_MAX_CARDS] = { "CPU", "MEMORY", "NETWORK", "TEMP" };
    g_layout = DASH_LAYOUT_NONE;
    for (uint32_t b = 0u; b < DISP_FB_COUNT; ++b) {
        g_dirty[b] = 0xFFu;
    }
    for (uint32_t i = 0u; i < DASH_MAX_CARDS; ++i) {
        copy_cstr(g_cards[i].title, defaults[i], sizeof(g_cards[i].title));
        copy_cstr(g_cards[i].value, "--", sizeof(g_cards[i].value));
        g_cards[i].progress_pm = 0u;
        g_cards[i].status = 1u;
        g_cards[i].accent = (uint8_t)i;
        g_cards[i].sample_head = 0u;
        g_cards[i].sample_count = 0u;
    }
}

void dashboard_invalidate_all_buffers(void) {
    for (uint32_t b = 0u; b < DISP_FB_COUNT; ++b) {
        g_dirty[b] = 0xFFu;
    }
}

void dashboard_invalidate_buffer(uint32_t fb_idx) {
    g_dirty[fb_idx % DISP_FB_COUNT] = 0xFFu;
}

uint32_t dashboard_active_layout(void) {
    return g_layout;
}

int dashboard_select_layout(uint32_t layout_id) {
    if (layout_id > DASH_LAYOUT_2WIDE2) {
        return -1;
    }
    g_layout = layout_id;
    dashboard_invalidate_all_buffers();
    return 0;
}

int dashboard_apply_items(const tdof_widget_item_t *items, uint32_t count) {
    if (!items || count == 0u || count > DASH_MAX_BATCH_ITEMS) {
        return -1;
    }
    for (uint32_t i = 0u; i < count; ++i) {
        if (items[i].widget_id >= DASH_MAX_CARDS) {
            return -1;
        }
    }
    uint8_t touched = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        const tdof_widget_item_t *it = &items[i];
        dash_card_t *card = &g_cards[it->widget_id];
        uint8_t m = it->update_mask;
        if (m & DASH_UPD_TITLE) {
            copy_cstr(card->title, it->title, sizeof(card->title));
        }
        if (m & DASH_UPD_VALUE) {
            copy_cstr(card->value, it->value, sizeof(card->value));
        }
        if (m & DASH_UPD_PROGRESS) {
            card->progress_pm = it->progress_pm > 1000u ? 1000u : it->progress_pm;
        }
        if (m & DASH_UPD_SAMPLE) {
            card->samples[card->sample_head] = it->chart_sample > 1000u ? 1000u : it->chart_sample;
            card->sample_head = (uint8_t)((card->sample_head + 1u) % DASH_CHART_SAMPLES);
            if (card->sample_count < DASH_CHART_SAMPLES) {
                card->sample_count++;
            }
        }
        if (m & DASH_UPD_STATUS) {
            card->status = it->status & 3u;
        }
        if (m & DASH_UPD_ACCENT) {
            card->accent = (uint8_t)(it->accent % 6u);
        }
        if (m) {
            touched |= (uint8_t)(1u << it->widget_id);
        }
    }
    if (touched) {
        for (uint32_t b = 0u; b < DISP_FB_COUNT; ++b) {
            g_dirty[b] |= touched;
        }
    }
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < DASH_MAX_CARDS; ++i) {
        if (touched & (1u << i)) {
            n++;
        }
    }
    return (int)n;
}

uint32_t dashboard_render_buffer(uint32_t fb_idx, uint32_t fb_addr) {
    fb_idx %= DISP_FB_COUNT;
    uint32_t *fb_words = (uint32_t *)(uintptr_t)fb_addr;
    const card_box_t *boxes = (g_layout == DASH_LAYOUT_2WIDE2) ? g_layout_2wide2 : g_layout_4card;
    uint8_t mask = g_dirty[fb_idx];
    if (mask & 0x80u) {
        vyuy_fill_screen(fb_words, COL_BG);
        mask = 0x0Fu;
    }
    uint32_t drawn = 0u;
    for (uint32_t i = 0u; i < DASH_MAX_CARDS; ++i) {
        if (mask & (1u << i)) {
            draw_card(fb_words, &boxes[i], &g_cards[i]);
            drawn++;
        }
    }
    g_dirty[fb_idx] = 0u;
    return drawn;
}
