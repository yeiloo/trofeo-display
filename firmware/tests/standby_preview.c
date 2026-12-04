/* Host harness: run the real standby.c against three mock 1920x462 buffers and dump
 * the front buffer after every animation step as raw RGB565 frames (24 per second).
 * The status follows a short script: new image counting down, waiting for a host,
 * then a High-Speed host connected. Used by tools/standby_preview.py.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "display.h"
#include "profile.h"
#include "standby.h"

#define W 1920
#define H 462

static uint16_t g_buf[DISP_FB_COUNT][H][W];
static uint32_t g_front;
static uint32_t g_now;
static int g_commits;
static uint32_t g_hz;

uint32_t display_refresh_hz(void) { return g_hz ? g_hz : 48u; }

uint32_t profile_now(void) { return g_now; }

uint32_t display_acquire_back_buffer(uint32_t *out_idx) {
    uint32_t back = (g_front + 1u) % DISP_FB_COUNT;
    if (out_idx) *out_idx = back;
    return back;
}

uint32_t display_commit_buffer(uint32_t idx, int wait_vsync, uint32_t fmt) {
    (void)wait_vsync; (void)fmt;
    g_front = idx;
    g_commits++;
    return idx;
}

void display_fill(uint32_t fb, uint16_t color) {
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            g_buf[fb][y][x] = color;
}

void display_standby_rect(uint32_t fb, uint32_t left, uint32_t top,
                          uint32_t width, uint32_t height, uint16_t color) {
    if (left + width > W || top + height > H) {
        fprintf(stderr, "rect out of range: %u,%u %ux%u\n", left, top, width, height);
        exit(1);
    }
    for (uint32_t y = top; y < top + height; ++y)
        for (uint32_t x = left; x < left + width; ++x)
            g_buf[fb][y][x] = color;
}

/* `standby_preview page <state> <countdown> <hz> <out.raw>`: one full page, no animation. */

static int dump_page(int argc, char **argv) {
    if (argc < 6) return 2;
    g_hz = (uint32_t)atoi(argv[4]);
    standby_set_status((uint32_t)atoi(argv[2]), (uint32_t)atoi(argv[3]));
    standby_reset();
    standby_draw_page(0);
    FILE *out = fopen(argv[5], "wb");
    if (!out) return 1;
    fwrite(g_buf[0], sizeof(g_buf[0]), 1, out);
    fclose(out);
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "page") == 0) return dump_page(argc, argv);
    uint32_t steps = argc > 2 ? (uint32_t)atoi(argv[2]) : 24u * 20u;
    FILE *out = fopen(argc > 1 ? argv[1] : "standby_frames.raw", "wb");
    if (!out) return 1;
    for (uint32_t i = 0; i < DISP_FB_COUNT; ++i) standby_draw_page(i);
    standby_reset();
    const uint32_t step_ticks = PROFILE_TICK_HZ / 24u;
    for (uint32_t s = 0; s < steps; ++s) {
        uint32_t sec = s / 24u;
        if (sec < 6u) {
            standby_set_status(STANDBY_CONFIRM, 60u - sec);
        } else if (sec < 12u) {
            standby_set_status(STANDBY_WAITING, 0u);
        } else {
            standby_set_status(STANDBY_USB_HS, 0u);
        }
        g_now += step_ticks;
        standby_tick();
        fwrite(g_buf[g_front], sizeof(g_buf[0]), 1, out);
    }
    fclose(out);
    fprintf(stderr, "%u steps, %d commits\n", steps, g_commits);
    return 0;
}
