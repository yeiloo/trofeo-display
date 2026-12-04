#include "standby.h"

#include "display.h"
#include "font5x7.h"
#include "profile.h"
#include "proto.h"

/* Layout in standby coordinates (1920 x 462, as the viewer sees the panel). */
#define FRAME_X0       28u
#define FRAME_Y0       28u
#define FRAME_W        1864u
#define FRAME_H        406u
#define FRAME_LINE     2u
#define BOTTOM_LINE_Y  (FRAME_Y0 + FRAME_H - FRAME_LINE) /* 432 */
#define INFO_RIGHT     1860u                            /* right edge of the version block */

#define STATUS_X       142u
#define STATUS_Y       306u
#define STATUS_SCALE   4u
#define DOT_SIZE       28u                              /* = 7 rows x STATUS_SCALE */
#define STATUS_TEXT_X  (STATUS_X + DOT_SIZE + 20u)
#define STATUS_CLEAR_W 1500u
#define STATUS_CLEAR_H 40u

#define STANDBY_WARN   0xF5C8u /* #F5B841 amber: action needed */

/* Animation: 24 steps/s. The dot breathes every 3 s; the light sweeps the bottom
 * frame line for 2 s every 6 s. */
#define STEPS_PER_S    24u
#define BREATH_STEPS   72u
#define BREATH_LEVELS  16u
#define SWEEP_PERIOD   144u
#define SWEEP_STEPS    48u
#define SWEEP_LEN      320
#define SWEEP_SEGS     16

static uint32_t s_state = STANDBY_WAITING;
static uint32_t s_countdown;
static uint32_t s_key = 1u;          /* bumps when the status text changes */
static uint32_t s_step;
static uint32_t s_last_tick;
static uint8_t s_buf_ok[DISP_FB_COUNT];
static uint32_t s_buf_key[DISP_FB_COUNT];
static int32_t s_shown_anim = -1;    /* animation frame and status on scanout */
static uint32_t s_shown_key;

/* ---------------- Drawing helpers ---------------- */

static uint16_t mix565(uint16_t a, uint16_t b, uint32_t t255) {
    uint32_t ar = a >> 11, ag = (a >> 5) & 63u, ab = a & 31u;
    uint32_t br = b >> 11, bg = (b >> 5) & 63u, bb = b & 31u;
    uint32_t r = (ar * (255u - t255) + br * t255 + 127u) / 255u;
    uint32_t g = (ag * (255u - t255) + bg * t255 + 127u) / 255u;
    uint32_t bl = (ab * (255u - t255) + bb * t255 + 127u) / 255u;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}

static uint32_t text_width(const char *s, uint32_t scale) {
    uint32_t n = 0u;
    while (s[n]) {
        ++n;
    }
    return n ? (n * 6u - 1u) * scale : 0u;
}

static void draw_text(uint32_t fb, uint32_t left, uint32_t top, uint32_t scale,
                      uint16_t color, const char *s) {
    for (uint32_t i = 0u; s[i] != '\0'; ++i) {
        const uint8_t *g = font5x7_glyph(s[i]);
        if (!g) {
            continue;
        }
        uint32_t cell = left + i * 6u * scale;
        for (uint32_t y = 0u; y < 7u; ++y) {
            uint32_t x = 0u;
            while (x < 5u) { /* one rectangle per horizontal run of set pixels */
                if (!(g[y] & (16u >> x))) {
                    ++x;
                    continue;
                }
                uint32_t run = x;
                while (run < 5u && (g[y] & (16u >> run))) {
                    ++run;
                }
                display_standby_rect(fb, cell + x * scale, top + y * scale,
                                     (run - x) * scale, scale, color);
                x = run;
            }
        }
    }
}

static char *put_str(char *p, const char *s) {
    while (*s) {
        *p++ = *s++;
    }
    return p;
}

static char *put_uint(char *p, uint32_t v) {
    char tmp[10];
    uint32_t n = 0u;
    do {
        tmp[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v && n < sizeof(tmp));
    while (n) {
        *p++ = tmp[--n];
    }
    return p;
}

/* ---------------- Status line ---------------- */

static uint16_t status_color(void) {
    switch (s_state) {
    case STANDBY_USB_HS:
    case STANDBY_USB_FS:
        return STANDBY_ACCENT;
    case STANDBY_CONFIRM:
        return STANDBY_WARN;
    default:
        return STANDBY_SUB;
    }
}

static void status_text(char *buf) {
    char *p = buf;
    switch (s_state) {
    case STANDBY_USB_HS:
        p = put_str(p, "USB CONNECTED - HIGH SPEED");
        break;
    case STANDBY_USB_FS:
        p = put_str(p, "USB CONNECTED - FULL SPEED");
        break;
    case STANDBY_CONFIRM:
        p = put_str(p, "NEW FIRMWARE - CONFIRM WITHIN ");
        p = put_uint(p, s_countdown);
        p = put_str(p, " S");
        break;
    default:
        p = put_str(p, "WAITING FOR USB HOST");
        break;
    }
    *p = '\0';
}

static void draw_status_text(uint32_t fb) {
    char buf[48];
    status_text(buf);
    display_standby_rect(fb, STATUS_TEXT_X, STATUS_Y - 6u, STATUS_CLEAR_W, STATUS_CLEAR_H, STANDBY_BG);
    draw_text(fb, STATUS_TEXT_X, STATUS_Y, STATUS_SCALE, status_color(), buf);
}

/* Rounded dot; `level` 0..BREATH_LEVELS-1 from dim to full. */
static void draw_dot(uint32_t fb, uint32_t level) {
    uint32_t t = 70u + level * (255u - 70u) / (BREATH_LEVELS - 1u);
    uint16_t c = mix565(STANDBY_BG, status_color(), t);
    const uint32_t x = STATUS_X, y = STATUS_Y, d = DOT_SIZE;
    display_standby_rect(fb, x, y, d, d, STANDBY_BG);
    display_standby_rect(fb, x + 8u, y, d - 16u, d, c);
    display_standby_rect(fb, x, y + 8u, d, d - 16u, c);
    display_standby_rect(fb, x + 3u, y + 3u, d - 6u, d - 6u, c);
}

static uint32_t breath_level(uint32_t step) {
    uint32_t phase = step % BREATH_STEPS;
    uint32_t half = BREATH_STEPS / 2u;
    uint32_t tri = phase < half ? phase : BREATH_STEPS - phase; /* 0..half */
    return tri * (BREATH_LEVELS - 1u) / half;
}

/* Bottom frame line with the sweep highlight at `pos` (head x), or none when < 0. */
static void draw_bottom_line(uint32_t fb, int32_t head) {
    display_standby_rect(fb, FRAME_X0, BOTTOM_LINE_Y, FRAME_W, FRAME_LINE, STANDBY_BORDER);
    if (head < 0) {
        return;
    }
    const int32_t seg = SWEEP_LEN / SWEEP_SEGS;
    for (int32_t i = 0; i < SWEEP_SEGS; ++i) {
        int32_t x0 = head - SWEEP_LEN + i * seg, x1 = x0 + seg;
        if (x0 < (int32_t)FRAME_X0) x0 = (int32_t)FRAME_X0;
        if (x1 > (int32_t)(FRAME_X0 + FRAME_W)) x1 = (int32_t)(FRAME_X0 + FRAME_W);
        if (x0 >= x1) {
            continue;
        }
        /* brightness ramps up towards the head, so the light has a tail */
        uint32_t t = (uint32_t)(i + 1) * 255u / SWEEP_SEGS;
        display_standby_rect(fb, (uint32_t)x0, BOTTOM_LINE_Y, (uint32_t)(x1 - x0), FRAME_LINE,
                             mix565(STANDBY_BORDER, STANDBY_SUB, t));
    }
}

static int32_t sweep_head(uint32_t step) {
    uint32_t phase = step % SWEEP_PERIOD;
    if (phase >= SWEEP_STEPS) {
        return -1;
    }
    /* ease-in-out across the frame line, from fully left to fully right */
    uint32_t span = FRAME_W + SWEEP_LEN;
    uint32_t t = phase * 1024u / (SWEEP_STEPS - 1u);           /* 0..1024 */
    uint32_t eased = t < 512u ? (2u * t * t) / 1024u : 1024u - (2u * (1024u - t) * (1024u - t)) / 1024u;
    return (int32_t)(FRAME_X0 + eased * span / 1024u);
}

/* ---------------- Public API ---------------- */

void standby_set_status(uint32_t state, uint32_t countdown_s) {
    if (state != STANDBY_CONFIRM) {
        countdown_s = 0u;
    }
    if (state != s_state || countdown_s != s_countdown) {
        s_state = state;
        s_countdown = countdown_s;
        s_key++;
    }
}

void standby_draw_page(uint32_t fb) {
    display_fill(fb, STANDBY_BG);

    /* Frame */
    display_standby_rect(fb, FRAME_X0, FRAME_Y0, FRAME_W, FRAME_LINE, STANDBY_BORDER);
    display_standby_rect(fb, FRAME_X0, BOTTOM_LINE_Y, FRAME_W, FRAME_LINE, STANDBY_BORDER);
    display_standby_rect(fb, FRAME_X0, FRAME_Y0, FRAME_LINE, FRAME_H, STANDBY_BORDER);
    display_standby_rect(fb, FRAME_X0 + FRAME_W - FRAME_LINE, FRAME_Y0, FRAME_LINE, FRAME_H, STANDBY_BORDER);

    /* Title block */
    display_standby_rect(fb, 96u, 104u, 10u, 254u, STANDBY_ACCENT);
    draw_text(fb, 140u, 118u, 10u, 0xFFFFu, "TROFEO VISION");
    draw_text(fb, 142u, 228u, 5u, STANDBY_SUB, "OPEN USB DISPLAY 1920X462");

    /* Version and refresh rate, right-aligned in the top right corner */
    draw_text(fb, INFO_RIGHT - text_width(FW_VERSION_STR, 3u), 52u, 3u, STANDBY_MUTED, FW_VERSION_STR);
    char hz[12];
    char *p = put_uint(hz, display_refresh_hz());
    p = put_str(p, " HZ");
    *p = '\0';
    draw_text(fb, INFO_RIGHT - text_width(hz, 3u), 84u, 3u, STANDBY_MUTED, hz);

    draw_status_text(fb);
    draw_dot(fb, breath_level(s_step));
}

void standby_reset(void) {
    for (uint32_t i = 0u; i < DISP_FB_COUNT; ++i) {
        s_buf_ok[i] = 0u;
    }
    s_step = 0u;
    s_shown_anim = -1;
    s_last_tick = profile_now();
}

void standby_tick(void) {
    const uint32_t period = PROFILE_TICK_HZ / STEPS_PER_S;
    uint32_t now = profile_now();
    if ((uint32_t)(now - s_last_tick) < period) {
        return;
    }
    /* After a long stall (flash write, USB burst), resume instead of fast-forwarding. */
    s_last_tick = ((uint32_t)(now - s_last_tick) > 4u * period) ? now : s_last_tick + period;
    s_step++;

    /* Animation frame id: changes only when something visible moves. */
    int32_t head = sweep_head(s_step);
    int32_t anim = (int32_t)(breath_level(s_step) << 16) ^ (head + 1);

    if (anim == s_shown_anim && s_key == s_shown_key && s_step > 1u) {
        return; /* nothing visible changed */
    }
    uint32_t idx;
    uint32_t fb = display_acquire_back_buffer(&idx);
    int full = !s_buf_ok[idx];
    int text = full || s_buf_key[idx] != s_key;
    if (full) {
        standby_draw_page(fb);
        s_buf_ok[idx] = 1u;
    } else if (text) {
        draw_status_text(fb);
    }
    s_buf_key[idx] = s_key;
    draw_dot(fb, breath_level(s_step));
    draw_bottom_line(fb, head);
    (void)display_commit_buffer(idx, 0, DISP_FMT_RGB565);
    s_shown_anim = anim;
    s_shown_key = s_key;
}
