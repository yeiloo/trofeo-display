#ifndef TROFEO_DISPLAY_H
#define TROFEO_DISPLAY_H

#include <stdint.h>

/* Trofeo Vision 9.16" Autonomous MIPI DSI + PPU/TFT2 Display Driver
 *
 * Physical panel scan geometry: 600 x 1920. The 462 visible portrait columns
 * fit in the 544-pixel scanout stride. Each buffer fits within one 2 MiB window
 * so TFT2 can scan to the end of the long axis without wrapping.
 *
 * Triple-buffered DDR framebuffers (RGB565 or VYUY, 544 * 1920 * 2 each):
 *   - FB0: 0x00200000 .. 0x003FDFFF
 *   - FB1: 0x00400000 .. 0x005FDFFF
 *   - FB2: 0x00600000 .. 0x007FDFFF
 */

#define DISP_FB_WIDTH        544u
#define DISP_FB_HEIGHT       1920u
#define DISP_FB_BYTES        (DISP_FB_WIDTH * DISP_FB_HEIGHT * 2u)
#define DISP_VISIBLE_WIDTH   1920u
#define DISP_VISIBLE_HEIGHT  462u

#define DISP_FB0_ADDR        0x00200000u
#define DISP_FB1_ADDR        0x00400000u
#define DISP_FB2_ADDR        0x00600000u
#define DISP_FB_COUNT        3u
#define DISP_BOOT_BRIGHTNESS 70u

#define DISP_FMT_RGB565      0u
#define DISP_FMT_VYUY        8u

/* Standby screen palette (RGB565) */
#define STANDBY_BG           0x10C5u /* #101B2D deep navy */
#define STANDBY_BORDER       0x320Bu /* #31435E subtle frame */
#define STANDBY_ACCENT       0x4737u /* #47E5BB mint accent */
#define STANDBY_SUB          0x9EFCu /* #9BDFE2 soft cyan */
#define STANDBY_MUTED        0x6C35u /* #6E86A8 muted slate */

/* Initialize MIPI DSI 4-Lane PHY, JD9365DA (206 DCS cmds), PPU/TFT2,
 * draw the standby screen into FB0, and enable display & backlight.
 */
void display_init(uint32_t initial_brightness, uint32_t refresh_mode);

/* Active panel refresh profile (0 = 48 Hz stock, 1 = 55 Hz, 2 = 60 Hz) and its nominal rate. */
uint32_t display_refresh_mode(void);
uint32_t display_refresh_hz(void);

/* Prepare the next free buffer for an external write and return its DMA address. */
uint32_t display_back_buffer_idx(void);
uint32_t display_buffer_addr(uint32_t idx);
uint32_t display_back_buffer_addr(void);
uint32_t display_acquire_back_buffer(uint32_t *out_idx);
uint32_t display_front_buffer_addr(void);
uint32_t display_scanout_generation(void);
uint32_t display_back_buffer_age(uint32_t format);

/* Triple-buffer queue helpers: mark logical presentation vs hardware scanout flip. */
void display_set_queued_idx(uint32_t idx);
void display_mark_buffer_presented(uint32_t idx, uint32_t fmt);
uint32_t display_activate_buffer(uint32_t idx, uint32_t fmt);
uint32_t display_commit_buffer(uint32_t idx, int wait_vsync, uint32_t fmt);

/* Switch TFT2 format and scanout address to the next free buffer. */
uint32_t display_swap_buffers(int wait_vsync, uint32_t fmt);

/* Draw the standby screen into a buffer (no swap). */
void display_draw_standby(uint32_t fb_addr);

/* Fill a rectangle in upright standby coordinates (1920 x 462, as drawn on screen). */
void display_standby_rect(uint32_t fb_addr, uint32_t left, uint32_t top,
                          uint32_t width, uint32_t height, uint16_t color);

/* Present the dark standby screen on the inactive buffer and swap to it. */
uint32_t display_present_idle_screen(int wait_vsync);

/* Poll and clear the TFT2 hardware VSYNC flag; returns 1 if a new VSYNC occurred. */
int display_poll_vsync(void);
uint32_t display_vsync_count(void);

/* Present a static calibration pattern or move its marker for a nonzero tick. */
uint32_t display_present_test_pattern(uint32_t frame_tick, int wait_vsync);

/* Fill a native framebuffer with one RGB565 color. */
void display_fill(uint32_t fb_addr, uint16_t color);

#endif /* TROFEO_DISPLAY_H */
