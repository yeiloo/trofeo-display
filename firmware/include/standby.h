#ifndef TROFEO_STANDBY_H
#define TROFEO_STANDBY_H

#include <stdint.h>

/* Standby status page (0.15, replaces the whale).
 *
 * Shows what the screen is doing so a user can tell it is alive: a status line
 * (waiting for a host, USB connected and its speed, or a new image counting down to
 * the stock fallback), the firmware version and refresh rate. A breathing dot next to
 * the status and a light sweeping along the bottom frame line are the only motion.
 *
 * Hardware independent: it draws through display_fill() / display_standby_rect() and
 * the triple-buffer calls, so tools/standby_preview.py can run it on a computer.
 */

enum {
    STANDBY_WAITING = 0,   /* no USB host has configured the device */
    STANDBY_USB_HS = 1,    /* host connected, High-Speed */
    STANDBY_USB_FS = 2,    /* host connected, Full-Speed */
    STANDBY_CONFIRM = 3,   /* new image not confirmed yet: countdown to the stock fallback */
};

/* Current status; cheap, call every loop. The page updates on the next tick. */
void standby_set_status(uint32_t state, uint32_t countdown_s);

/* Draw the full page (background, text, current status) into one buffer. */
void standby_draw_page(uint32_t fb_addr);

/* Standby screen (re)shown: every buffer needs a full redraw before use. */
void standby_reset(void);

/* Advance and draw the animation at its own pace (24 steps/s). Call after VSYNC
 * while the standby screen is on scanout. */
void standby_tick(void);

#endif /* TROFEO_STANDBY_H */
