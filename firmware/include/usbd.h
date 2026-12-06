#ifndef TROFEO_USBD_H
#define TROFEO_USBD_H

#include <stdint.h>

/* GP328xxA Bare-Metal USB 2.0 High-Speed Device Driver (0xD1100000)
 *
 * Exposes Vendor-Specific WinUSB interface (VID 0x0416, PID 0x540F):
 *   - EP0 Control (64 B) with MSFT100 / WINUSB OS descriptors (zero-driver on Windows, libusb on macOS)
 *   - EP1 Bulk IN  (0x81, 512 B, FIFO for <512 B / DMA for 512 B multiples)
 *   - EP9 Bulk OUT (0x09, 512 B, Hardware DMA for any 512 B multiple)
 */

#define USBD_OPEN_VID  0x0416u
#define USBD_OPEN_PID  0x540Fu

void usbd_init(void);
void usbd_disconnect(void);

/* Drop off the bus for off_ms, then re-initialise the controller so the host
 * re-enumerates the device. Clears all endpoint state on both sides.
 */
void usbd_reattach(uint32_t off_ms);

/* Bulk IN health: a send the host never accepted within its timeout is aborted
 * (EP1 DMA and FIFO flushed) and counted. usbd_take_in_failure() returns 1 once per
 * failure so the caller can re-attach. Bus resets are counted to tell when the host
 * has re-enumerated.
 */
int usbd_take_in_failure(void);
uint32_t usbd_in_failure_count(void);
uint32_t usbd_bus_reset_count(void);
uint32_t usbd_reattach_count(void);

/* SETUP packets handled since power-on. The protocol loop compares it across bus
 * resets to spot a link that resets but never delivers a SETUP (1.2).
 */
uint32_t usbd_setup_count(void);

/* EP0 vendor request 0x54 (0.14). Returns a 64-byte diagnostic block; with wValue 1
 * the host also asks for a re-attach. usbd_take_reattach_request() returns 0, or
 * 0x100 | next init variant (0xFF = keep), once per request.
 */
uint32_t usbd_take_reattach_request(void);

/* Controller init variants (0.14, volatile, applied by the next usbd_init()).
 * Diagnostic only, not part of public API v1; 0 is the default.
 */
#define USBD_INIT_PHY_SETTLE    0x1u /* ~2 ms after connecting, read 0x024 between PHY writes */
#define USBD_INIT_CTRL_LOW_SET  0x2u /* UDC_CTRL[15:0] = 0xFFFF instead of 0 */
#define USBD_INIT_LEGACY_SPEED  0x4u /* 0.13 speed check: one read per call, no latch (A/B only) */
/* Bits 3-4 (0.15, experiment): value written to UDC_SPEED (0x3B4)[1:0] instead of the default 2.
 * 0 -> 2 (default), 1 -> 0, 2 -> 1, 3 -> 3. Used to look for a forced Full-Speed mode
 * so Full-Speed hosts (ESP32-S3) can be reproduced on a High-Speed computer. */
#define USBD_INIT_SPEED_SHIFT   3u
#define USBD_INIT_SPEED_MASK    0x18u
/* Bit 5 (2026-12-04): also write 0x13B to the PHY (PHY_CTRL 7), as App0 and 0.10-1.0 did.
 * The default keeps the PHY's own value (reads back 0x119): with 0x13B a direct ESP32-S3
 * (Full-Speed only) link never leaves the high-speed handshake (0x3B8 stays 0x22) and
 * never sees a SETUP; with 0x119 it falls back to Full-Speed and streams. High-Speed on
 * macOS measured the same either way. Kept for A/B on other hosts. */
#define USBD_INIT_PHY_LEGACY    0x20u
#define USBD_INIT_VARIANT_MAX   0x3Fu
int usbd_set_init_variant(uint32_t variant);
uint32_t usbd_init_variant(void);

/* Poll USB controller (handles Reset, SETUP, EP0 IN/OUT, SetConfig, Suspend/Resume).
 * Call continuously in main loop. Returns 1 if device is configured, 0 otherwise.
 */
int usbd_poll(void);

/* USB diagnostic build only (build.py --usb-diag): prints buffered controller events
 * over UART1 without blocking. Call from the main loop; a no-op in normal builds. */
#ifdef TDOF_USB_DIAG
void usbd_diag_drain(void);
#else
static inline void usbd_diag_drain(void) {}
#endif

int usbd_is_configured(void);
int usbd_is_high_speed(void);
uint32_t usbd_bulk_mps(void);

/* Non-blocking Bulk OUT DMA on EP 0x09 (len MUST be a non-zero multiple of 512, buf 4-byte aligned). */
int usbd_bulk_out_start(void *buf, uint32_t len);
int usbd_bulk_out_done(void);

/* Blocking chunked Bulk OUT DMA receive. Optional on_wait runs while polling EP0. */
int usbd_bulk_out_recv(void *buf, uint32_t total_len, uint32_t timeout_ms,
                       void (*on_wait)(void));

/* Blocking Bulk IN send on EP 0x81 (buf 4-byte aligned; supports 1..511 B FIFO or 512 B-aligned DMA). */
int usbd_bulk_in_send(const void *buf, uint32_t len, uint32_t timeout_ms);

/* Largest High-Speed Bulk IN packet (64..512, step 64; default 512). Below 512 every
 * packet is short, so the host must read each one as its own transfer. Works around
 * hosts that reject long IN packets from this board (seen on an Apple Silicon Mac).
 */
int usbd_set_in_packet_limit(uint32_t bytes);
uint32_t usbd_in_packet_limit(void);

#endif /* TROFEO_USBD_H */
