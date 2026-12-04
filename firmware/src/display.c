#include "font5x7.h"
#include "standby.h"
#include "display.h"
#include "gp328xxa_regs.h"
#include "jd9365da_init.h"
#include "profile.h"
#include "proto.h"
#include "pwm_bl.h"
#include "uart.h"

#include <stdbool.h>

/* Verified GP328xxA MIPI DSI (0xD1500000) & PPU/TFT2 (0xD0500000) MMIO Registers */
#define DSI_REG(off)     REG32(MIPI_DSI_BASE + (off))
#define PPU_REG(off)     REG32(PPU_TFT_BASE + (off))

#define R_SYS_PCLK_DIV   REG32(SYSCTRL_BASE + 0x0078u)
#define R_SYS_BCLK_DIV   REG32(SYSCTRL_BASE + 0x0084u)
#define R_SYS_DSI_CLK    REG32(SYSCTRL_BASE + 0x00D0u)
#define R_GPIO_MIPI_MUX  REG32(GPIO_BASE + 0x00ACu)
#define R_GPIO_TFT_MUX   REG32(GPIO_BASE + 0x0174u)
#define SCANOUT_WINDOW_BYTES 0x00200000u

/* Panel refresh profiles (index = settings refresh mode). Only PLL dividers,
 * DSI blanking/D-PHY timing and PPU totals change. Voltage and JD9365DA init
 * registers are NEVER modified. Profile 3 (PHY7) is build-verified only and is
 * not selectable through the settings.
 */
typedef struct {
    uint32_t pclk_div;
    uint32_t bclk_div;
    uint32_t phy_freq_sel;
    uint32_t dsi_h_timing;
    uint32_t dsi_v_timing;
    uint32_t dsi_r14;
    uint32_t dsi_r18;
    uint32_t dsi_r1c;
    uint32_t dsi_r20;
    uint32_t ppu_vtotal_m1; /* PPU_REG(0x2C4) is an 11-bit field */
    uint32_t ppu_htotal_m1;
    uint32_t hz;
} disp_timing_t;

#define DSI_H(a, b, c) (((a) << 24) | (((b) << 12) & 0x00FFF000u) | ((c) & 0xFFFu))
#define DSI_V_STOCK    ((2u << 16) | (0x11u << 8) | 0x18u) /* VFP=24 */

static const disp_timing_t k_timings[] = {
    /* 0: 48.04 Hz stock. PCLK 513/8 = 64.125 MHz, BCLK 513/7 = 73.286 MHz */
    { 0x00008700u, 0x00008686u, 6u, DSI_H(23u, 23u, 46u), DSI_V_STOCK,
      (19u << 16) | 6u, (7u << 16) | 40u, (11u << 25) | (0x10u << 16) | 0x68u,
      (5u << 25) | (5u << 16) | 28u, 0x7AAu, 0x2A7u, 48u },
    /* 1: 54.90 Hz. PCLK 513/7 = 73.286 MHz, BCLK 513/6 = 85.5 MHz */
    { 0x00008600u, 0x00008585u, 6u, DSI_H(23u, 23u, 46u), DSI_V_STOCK,
      (19u << 16) | 6u, (7u << 16) | 40u, (11u << 25) | (0x10u << 16) | 0x68u,
      (5u << 25) | (5u << 16) | 28u, 0x7AAu, 0x2A7u, 55u },
    /* 2: 59.99 Hz. PCLK = BCLK = 513/6 = 85.5 MHz, H_TOTAL 726 */
    { 0x00008500u, 0x00008585u, 6u, DSI_H(20u, 20u, 86u), DSI_V_STOCK,
      (19u << 16) | 6u, (7u << 16) | 40u, (11u << 25) | (0x10u << 16) | 0x68u,
      (5u << 25) | (5u << 16) | 28u, 0x7AAu, 0x2D5u, 60u },
    /* 3: 59.99 Hz PHY7. BCLK 513/5 = 102.6 MHz (build-verified only) */
    { 0x00008500u, 0x00008484u, 7u, DSI_H(24u, 24u, 103u), DSI_V_STOCK,
      (23u << 16) | 8u, (8u << 16) | 49u, (14u << 25) | (0x10u << 16) | 0x68u,
      (5u << 25) | (7u << 16) | 34u, 0x7AAu, 0x2D5u, 60u },
};

#define DISP_TIMING_COUNT (sizeof(k_timings) / sizeof(k_timings[0]))

static const disp_timing_t *g_timing = &k_timings[0];
static uint32_t g_refresh_mode;

uint32_t display_refresh_hz(void) {
    return g_timing->hz;
}

uint32_t display_refresh_mode(void) {
    return g_refresh_mode;
}

_Static_assert(DISP_FB_BYTES <= SCANOUT_WINDOW_BYTES, "TFT2 frame must fit in one scanout window");
_Static_assert(DISP_FB_BYTES % 512u == 0u, "Native frame must be USB packet aligned");
_Static_assert(DISP_FB0_ADDR % SCANOUT_WINDOW_BYTES == 0u &&
               DISP_FB1_ADDR % SCANOUT_WINDOW_BYTES == 0u &&
               DISP_FB2_ADDR % SCANOUT_WINDOW_BYTES == 0u, "TFT2 buffers must be window aligned");

static uint32_t g_front_idx = 0u;
static uint32_t g_queued_idx = UINT32_MAX;
static uint32_t g_vsync_count;
static uint32_t g_generation;
static uint32_t g_buffer_generation[DISP_FB_COUNT];
static uint32_t g_buffer_format[DISP_FB_COUNT] = { DISP_FMT_RGB565, UINT32_MAX, UINT32_MAX };
static uint32_t g_format = UINT32_MAX;
static const uint32_t g_fb_addrs[DISP_FB_COUNT] = { DISP_FB0_ADDR, DISP_FB1_ADDR, DISP_FB2_ADDR };
/* Zero means a valid static pattern; UINT32_MAX means another frame was written. */
static uint32_t g_marker_x[DISP_FB_COUNT] = { UINT32_MAX, UINT32_MAX, UINT32_MAX };

/* ---------------- MIPI DSI Low-Level DCS Helpers ---------------- */

static void dsi_send_generic_long(uint8_t dt, const uint8_t *payload, uint8_t len) {
    DSI_REG(0x28u) = ((uint32_t)len << 8) | (uint32_t)dt;
    uint32_t off = 0u;
    while (off < (uint32_t)len) {
        uint32_t rem = (uint32_t)len - off;
        uint32_t w = (uint32_t)payload[off];
        if (rem >= 2u) w |= ((uint32_t)payload[off + 1u] << 8);
        if (rem >= 3u) w |= ((uint32_t)payload[off + 2u] << 16);
        if (rem >= 4u) w |= ((uint32_t)payload[off + 3u] << 24);
        DSI_REG(0x2Cu) = w;
        off += 4u;
    }
}

static void dsi_send_short(uint8_t dt, const uint8_t *payload, uint8_t len) {
    uint32_t w = (uint32_t)dt;
    if (len >= 1u) w |= ((uint32_t)payload[0] << 8);
    if (len >= 2u) w |= ((uint32_t)payload[1] << 16);
    DSI_REG(0x24u) = w;
}

static void jd9365da_send_init_table(void) {
    /* Hardware reset sequence on IOC[5] (0x25): H 100ms -> L 120ms -> H 120ms */
    gpio_set_dir(PIN_IOC5_LCD_RST, 1u);
    gpio_write(PIN_IOC5_LCD_RST, 1u);
    delay_ms(100u);
    gpio_write(PIN_IOC5_LCD_RST, 0u);
    delay_ms(120u);
    gpio_write(PIN_IOC5_LCD_RST, 1u);
    delay_ms(120u);

    /* Configure DSI lane mapping and send initial wake command */
    DSI_REG(0x48u) = 0x00003210u;
    DSI_REG(0x24u) = 0x00000115u;
    delay_ms(150u);

    const uint8_t *p = jd9365da_init_stream;
    while (*p != 0x00u) {
        uint8_t dt = p[0];
        uint8_t len = p[1];
        if (dt == 0xFAu) {
            delay_ms((uint32_t)len * 10u);
            p += 2u;
        } else {
            const uint8_t *payload = p + 2u;
            if ((dt & 0xEFu) == 0x29u) {
                dsi_send_generic_long(dt, payload, len);
            } else {
                dsi_send_short(dt, payload, len);
            }
            /* Small LP command spacing (~100 us, cache-independent via Timer3) */
            uint32_t lp_start = profile_now();
            while ((uint32_t)(profile_now() - lp_start) < 67u) {
                __asm__ volatile("nop");
            }
            p += 2u + len;
        }
    }
}

static void display_set_format(uint32_t fmt) {
    if (g_format == fmt) {
        return;
    }
    /* Configure PPU/TFT2 scanout pixel format */
    uint32_t v1f8 = PPU_REG(0x1F8u) & 0xFEFFFFFFu;
    uint32_t v1fc = PPU_REG(0x1FCu) & 0xFFCFFAFFu;
    if (fmt == DISP_FMT_VYUY) {
        v1fc |= 0x00300500u; /* TFT2 mode 8: V0, Y0, U0, Y1 */
    }
    /* case 0 (RGB565): leaves format bits cleared */
    v1fc |= 0x00000080u;     /* Enable TFT2 output */
    v1fc &= 0xFEFFFFFFu;
    PPU_REG(0x1F8u) = v1f8;
    PPU_REG(0x1FCu) = v1fc;
    g_format = fmt;
}

/* Landscape drawing coordinates, rotated clockwise into the portrait buffer. */
static void fill_rect(volatile uint16_t *fb, uint32_t left, uint32_t top,
                      uint32_t width, uint32_t height, uint16_t color) {
    uint32_t start = DISP_FB_WIDTH - top - height;
    uint32_t pair = ((uint32_t)color << 16) | color;
    for (uint32_t x = left; x < left + width; ++x) {
        volatile uint16_t *row = fb + x * DISP_FB_WIDTH + start;
        uint32_t remaining = height;
        if (start & 1u) {
            *row++ = color;
            --remaining;
        }
        volatile uint32_t *pairs = (volatile uint32_t *)row;
        for (uint32_t y = 0u; y < remaining / 2u; ++y) {
            pairs[y] = pair;
        }
        if (remaining & 1u) {
            row[remaining - 1u] = color;
        }
    }
}

/* Rotate standby coordinates 180 degrees while keeping native columns 0..461. */
static void fill_standby_rect(volatile uint16_t *fb, uint32_t left, uint32_t top,
                              uint32_t width, uint32_t height, uint16_t color) {
    fill_rect(fb, DISP_VISIBLE_WIDTH - left - width, DISP_FB_WIDTH - top - height,
              width, height, color);
}

void display_fill(uint32_t fb_addr, uint16_t color) {
    volatile uint32_t *fb = (volatile uint32_t *)(uintptr_t)fb_addr;
    uint32_t pair = ((uint32_t)color << 16) | color;
    for (uint32_t i = 0u; i < DISP_FB_BYTES / sizeof(*fb); ++i) {
        fb[i] = pair;
        if ((i & 0x1fffu) == 0u) {
            (void)profile_now();
        }
    }
}

static void draw_text(volatile uint16_t *fb, uint32_t left, uint32_t top,
                      uint32_t scale, uint16_t color, const char *text) {
    for (uint32_t i = 0u; text[i] != '\0'; ++i) {
        const uint8_t *g = font5x7_glyph(text[i]);
        if (!g) {
            continue;
        }
        for (uint32_t y = 0u; y < 7u; ++y) {
            for (uint32_t x = 0u; x < 5u; ++x) {
                if (g[y] & (16u >> x)) {
                    fill_rect(fb, left + (i * 6u + x) * scale, top + y * scale, scale, scale, color);
                }
            }
        }
    }
}

static void draw_label(volatile uint16_t *fb, uint32_t left, uint32_t top, const char *text) {
    const uint32_t scale = 3u;
    uint32_t length = 0u;
    while (text[length]) {
        ++length;
    }
    fill_rect(fb, left, top, (length * 6u + 1u) * scale, 9u * scale, 0u);
    draw_text(fb, left + scale, top + scale, scale, 0xFFFFu, text);
}

static void draw_idle_screen(uint32_t fb_addr) {
    standby_draw_page(fb_addr);
}

static const uint16_t pattern_bars[] = {
    0xF800u, 0x07E0u, 0x001Fu, 0xFFE0u, 0x07FFu, 0xF81Fu, 0xFFFFu, 0x2104u,
};
#define BAR_WIDTH       (DISP_FB_HEIGHT / 8u)
#define GRADIENT_STEP   (DISP_FB_HEIGHT / 64u)
#define GRADIENT_TOP    320u
#define GRADIENT_HEIGHT 64u
#define MARKER_WIDTH    10u
#define MARKER_MARGIN   10u

static uint16_t gradient_color(uint32_t x) {
    uint32_t level = x / GRADIENT_STEP;
    return (uint16_t)(((level >> 1) << 11) | (level << 5) | (level >> 1));
}

static void draw_test_background(volatile uint16_t *fb) {
    static const struct {
        uint16_t y;
        uint16_t label_top;
        const char *label;
    } guides[] = {
        {90, 98, "Y 090"}, {535, 501, "Y 535"},
    };
    for (uint32_t i = 0u; i < 8u; ++i) {
        fill_rect(fb, i * BAR_WIDTH, 0u, BAR_WIDTH, DISP_FB_WIDTH, pattern_bars[i]);
    }
    for (uint32_t x = 0u; x < DISP_FB_HEIGHT; x += GRADIENT_STEP) {
        fill_rect(fb, x, GRADIENT_TOP, GRADIENT_STEP, GRADIENT_HEIGHT, gradient_color(x));
    }
    for (uint32_t i = 0u; i < sizeof(guides) / sizeof(guides[0]); ++i) {
        fill_rect(fb, 0u, guides[i].y, DISP_FB_HEIGHT, 3u, 0u);
        draw_label(fb, 20u, guides[i].label_top, guides[i].label);
        draw_label(fb, 1780u, guides[i].label_top, guides[i].label);
    }
    fill_rect(fb, 0u, 0u, 6u, DISP_FB_WIDTH, 0xFFFFu);
    fill_rect(fb, DISP_FB_HEIGHT - 6u, 0u, 6u, DISP_FB_WIDTH, 0xFFFFu);
    draw_label(fb, 20u, 240u, "LEFT");
    draw_label(fb, 1780u, 240u, "R");
    draw_label(fb, 865u, 240u, "TROFEO V0.10");
}

void display_draw_standby(uint32_t fb_addr) {
    draw_idle_screen(fb_addr);
}

void display_standby_rect(uint32_t fb_addr, uint32_t left, uint32_t top,
                          uint32_t width, uint32_t height, uint16_t color) {
    fill_standby_rect((volatile uint16_t *)(uintptr_t)fb_addr, left, top, width, height, color);
}

uint32_t display_present_idle_screen(int wait_vsync) {
    uint32_t idx;
    uint32_t back_addr = display_acquire_back_buffer(&idx);
    draw_idle_screen(back_addr);
    return display_commit_buffer(idx, wait_vsync, DISP_FMT_RGB565);
}

int display_poll_vsync(void) {
    if ((PPU_REG(0x18Cu) & 0x00080000u) != 0u) {
        PPU_REG(0x18Cu) = 0x00080000u;
        g_vsync_count++;
        (void)profile_now();
        return 1;
    }
    return 0;
}

uint32_t display_vsync_count(void) {
    return g_vsync_count;
}

uint32_t display_present_test_pattern(uint32_t frame_tick, int wait_vsync) {
    uint32_t back = display_back_buffer_idx();
    volatile uint16_t *fb = (volatile uint16_t *)(uintptr_t)g_fb_addrs[back];
    uint32_t old_x = g_marker_x[back];
    if (old_x == UINT32_MAX) {
        draw_test_background(fb);
    } else if (old_x != 0u) {
        /* Restore the small portion of the fixed pattern covered by the previous marker. */
        for (uint32_t x = old_x; x < old_x + MARKER_WIDTH; ++x) {
            uint16_t bar = pattern_bars[x / BAR_WIDTH];
            fill_rect(fb, x, GRADIENT_TOP - MARKER_MARGIN, 1u, MARKER_MARGIN, bar);
            fill_rect(fb, x, GRADIENT_TOP, 1u, GRADIENT_HEIGHT, gradient_color(x));
            fill_rect(fb, x, GRADIENT_TOP + GRADIENT_HEIGHT, 1u, MARKER_MARGIN, bar);
        }
    }
    uint32_t x = 0u;
    if (frame_tick != 0u) {
        x = 8u + (frame_tick % 119u) * 16u;
        uint32_t top = GRADIENT_TOP - MARKER_MARGIN;
        uint32_t height = GRADIENT_HEIGHT + 2u * MARKER_MARGIN;
        fill_rect(fb, x, top, MARKER_WIDTH, height, 0u);
        fill_rect(fb, x + 2u, top + 2u, MARKER_WIDTH - 4u, height - 4u, 0xFFFFu);
    }
    g_marker_x[back] = x;
    return display_commit_buffer(back, wait_vsync, DISP_FMT_RGB565);
}

void display_init(uint32_t initial_brightness, uint32_t refresh_mode) {
    uart1_puts("[DISP] Starting autonomous MIPI DSI + JD9365DA + PPU/TFT2 init...\n");
    if (refresh_mode >= DISP_TIMING_COUNT) {
        refresh_mode = 0u;
    }
    g_refresh_mode = refresh_mode;
    g_timing = &k_timings[refresh_mode];
    if (g_timing->ppu_vtotal_m1 > 0x7FFu) { /* 11-bit field wraps modulo 2048 */
        g_refresh_mode = 0u;
        g_timing = &k_timings[0];
    }
    uart1_puts("[DISP] Refresh profile ");
    uart1_put_u32(g_refresh_mode);
    uart1_puts(" (");
    uart1_put_u32(g_timing->hz);
    uart1_puts(" Hz)\n");

    /* 1. Prepare initial standby screen in FB0 BEFORE lighting backlight */
    g_front_idx = 0u;
    g_queued_idx = UINT32_MAX;
    draw_idle_screen(DISP_FB0_ADDR);
    g_marker_x[0] = UINT32_MAX;
    display_fill(DISP_FB1_ADDR, 0u);
    g_marker_x[1] = UINT32_MAX;
    display_fill(DISP_FB2_ADDR, 0u);
    g_marker_x[2] = UINT32_MAX;

    /* 2. Enable Timer/PPU clocks and reset PPU/TFT2 */
    sysctrl_clk_enable(0x1Bu, 1u);
    sysctrl_clk_enable(0x16u, 1u);
    sysctrl_clk_enable(0x13u, 1u);
    R_SYS_CLK_EN0 = (R_SYS_CLK_EN0 | (1u << 13)) & 0xFFFFu;

    PPU_REG(0x140u) = 0u;
    PPU_REG(0x2C0u) = 0u;
    PPU_REG(0x3C8u) &= ~0x00200000u;
    PPU_REG(0x1FCu) = 0u;
    PPU_REG(0x188u) = 0u;
    PPU_REG(0x18Cu) = 0xFFFFFFFFu;

    /* Configure TFT2 pinmux */
    R_GPIO_TFT_MUX = (R_GPIO_TFT_MUX & 0x9800FFFFu) | 0x60410000u;
    R_GPIO_TFT_MUX &= 0xF9FDFFFFu;

    /* 3. Enable MIPI DSI clock (R_SYS_DSI_CLK bit 2) */
    R_SYS_DSI_CLK = (R_SYS_DSI_CLK | 0x04u) & 0xFFFFu;

    /* 4. Power up LCD panel GPIOs (IOC[4]=1, IOE[7]=1, IOE[6]=0) & wait 100 ms */
    gpio_set_dir(PIN_IOC4_LCD_PWR, 1u);
    gpio_write(PIN_IOC4_LCD_PWR, 1u);
    gpio_set_dir(PIN_IOE7_LCD_PWR, 1u);
    gpio_write(PIN_IOE7_LCD_PWR, 1u);
    gpio_set_dir(PIN_IOE6_BL_EN, 1u);
    gpio_write(PIN_IOE6_BL_EN, 0u);
    delay_ms(100u);

    /* 5. Configure PCLK and BCLK dividers (default: 48 Hz stock; optional H6 profiles) */
    R_SYS_PCLK_DIV = (R_SYS_PCLK_DIV & 0x000040FFu) | g_timing->pclk_div;
    R_SYS_BCLK_DIV = g_timing->bclk_div;
    delay_ms(10u);

    /* 6. Initialize MIPI DSI PHY */
    DSI_REG(0x10u) = 3u;                                         /* DSI mode/divider */
    DSI_REG(0x90u) = (DSI_REG(0x90u) & 0xFFFFF8FFu) | (g_timing->phy_freq_sel << 8);
    R_GPIO_MIPI_MUX &= 0xFFFFF000u;                              /* Route MIPI DSI pins */

    /* Power on DSI PHY and wait for PLL lock */
    DSI_REG(0x38u) |= 0x80000000u;
    DSI_REG(0x3Cu) |= 0x01000001u;
    {
        uint32_t guard = 500000u;
        while (((DSI_REG(0x70u) & 0x01000000u) == 0u) && --guard) {}
    }

    DSI_REG(0x38u) &= 0x7FFFFFFFu;   /* Assert DSI reset */
    DSI_REG(0x3Cu) |= 0x00000002u;   /* Enter LP command mode */
    DSI_REG(0x38u) |= 0x80100000u;   /* Enable DSI lane clocks */
    DSI_REG(0x38u) |= 0x80000000u;   /* Release DSI reset */

    /* 7. Reset JD9365DA & send all 206 DCS initialization commands */
    jd9365da_send_init_table();

    /* 8. Configure MIPI DSI Video Mode timings */
    DSI_REG(0x00u) = g_timing->dsi_h_timing;
    DSI_REG(0x04u) = g_timing->dsi_v_timing;
    DSI_REG(0x08u) = 0x0780u;
    /* D-PHY HS/LP transition timing registers */
    DSI_REG(0x14u) = g_timing->dsi_r14;
    DSI_REG(0x18u) = g_timing->dsi_r18;
    DSI_REG(0x1Cu) = g_timing->dsi_r1c;
    DSI_REG(0x20u) = g_timing->dsi_r20;
    DSI_REG(0x74u) = 0x0000C350u;
    DSI_REG(0x4Cu) = 0x00000708u;
    DSI_REG(0x30u) = (DSI_REG(0x30u) & 0xFFFFCFFFu) | (1u << 12) | 0x30u;
    DSI_REG(0x34u) = (DSI_REG(0x34u) & 0xFFFFEEEEu) | 0x1100u;
    DSI_REG(0x78u) |= 1u;
    DSI_REG(0x3Cu) |= 0x1000u;
    DSI_REG(0x3Cu) &= ~2u;                                       /* Exit LP -> HS Video Mode */
    DSI_REG(0x3Cu) = (DSI_REG(0x3Cu) & 0xFFFFFFCFu) | (3u << 4); /* Select 4-Lane mode */

    /* 9. Configure PPU/TFT2 timing for the full 600x1920 panel scan. */
    PPU_REG(0x2C0u) = 0x00038334u;
    PPU_REG(0x2C4u) = g_timing->ppu_vtotal_m1;
    PPU_REG(0x2C8u) = 0x00000001u;
    PPU_REG(0x2CCu) = 0x0000001Au;
    PPU_REG(0x2D0u) = 0x00020799u;
    PPU_REG(0x2D4u) = g_timing->ppu_htotal_m1;
    PPU_REG(0x2D8u) = 0x00000013u;
    PPU_REG(0x2DCu) = 0x0001003Du;
    PPU_REG(0x2E0u) = 0x00040294u;
    PPU_REG(0x2C0u) |= 0x80000000u;
    PPU_REG(0x2D0u) = 0u;
    PPU_REG(0x2C0u) &= 0x7FFFFFFFu;
    PPU_REG(0x2E4u) = 0x07800258u; /* 600 x 1920 scanout */

    /* Keep the visible pixels at unity scale; the panel crops the padding columns. */
    PPU_REG(0x2FCu) = 0u;
    PPU_REG(0x2F8u) = 0xFFFFFFFFu;
    PPU_REG(0x36Cu) = ((DISP_FB_WIDTH << 16) & 0x07FF0000u) | (DISP_FB_HEIGHT & 0x7FFu);

    /* Point TFT2 framebuffer at FB0 and set RGB565 pixel format */
    PPU_REG(0x1E0u) = DISP_FB0_ADDR;
    display_set_format(DISP_FMT_RGB565);

    /* Wait for MIPI DSI ready, then enable TFT2 scanout */
    {
        uint32_t guard = 500000u;
        while (((DSI_REG(0x70u) & 1u) == 0u) && --guard) {}
    }
    PPU_REG(0x2C0u) |= 1u;

    /* 10. Turn on hardware PWM7 backlight! */
    delay_ms(30u);
    backlight_set(initial_brightness);
    uart1_puts("[DISP] Autonomous 544x1920 RGB565 display LIVE! FB0=0x00200000\n");
}

uint32_t display_back_buffer_idx(void) {
    if (g_queued_idx < DISP_FB_COUNT) {
        return 3u - g_front_idx - g_queued_idx;
    }
    return (g_front_idx + 1u) % DISP_FB_COUNT;
}

uint32_t display_buffer_addr(uint32_t idx) {
    return g_fb_addrs[idx % DISP_FB_COUNT];
}

uint32_t display_acquire_back_buffer(uint32_t *out_idx) {
    uint32_t back = display_back_buffer_idx();
    g_marker_x[back] = UINT32_MAX;
    g_buffer_format[back] = UINT32_MAX;
    if (out_idx) {
        *out_idx = back;
    }
    return g_fb_addrs[back];
}

uint32_t display_back_buffer_addr(void) {
    return display_acquire_back_buffer((uint32_t *)0);
}

uint32_t display_front_buffer_addr(void) {
    return g_fb_addrs[g_front_idx];
}

uint32_t display_scanout_generation(void) {
    return g_generation;
}

uint32_t display_back_buffer_age(uint32_t format) {
    uint32_t back = display_back_buffer_idx();
    return g_buffer_format[back] == format ? g_generation - g_buffer_generation[back] + 1u : 0u;
}

void display_set_queued_idx(uint32_t idx) {
    g_queued_idx = idx;
}

void display_mark_buffer_presented(uint32_t idx, uint32_t fmt) {
    idx %= DISP_FB_COUNT;
    g_buffer_generation[idx] = ++g_generation;
    g_buffer_format[idx] = fmt;
}

uint32_t display_activate_buffer(uint32_t idx, uint32_t fmt) {
    idx %= DISP_FB_COUNT;
    uint32_t next_addr = g_fb_addrs[idx];
    arm_drain_writes();
    display_set_format(fmt);
    PPU_REG(0x1E0u) = next_addr;
    g_front_idx = idx;
    if (g_queued_idx == idx) {
        g_queued_idx = UINT32_MAX;
    }
    return next_addr;
}

uint32_t display_commit_buffer(uint32_t idx, int wait_vsync, uint32_t fmt) {
    if (wait_vsync) {
        /* Clear & wait briefly for TFT2 VSYNC flag (bit 19 = 0x80000) */
        (void)display_poll_vsync();
        uint32_t start = profile_now();
        uint32_t guard = 350000u;
        while (!display_poll_vsync() && --guard &&
               profile_now() - start < PROFILE_TICK_HZ / 32u) {}
    }
    uint32_t next_addr = display_activate_buffer(idx, fmt);
    display_mark_buffer_presented(idx, fmt);
    return next_addr;
}

uint32_t display_swap_buffers(int wait_vsync, uint32_t fmt) {
    return display_commit_buffer(display_back_buffer_idx(), wait_vsync, fmt);
}
