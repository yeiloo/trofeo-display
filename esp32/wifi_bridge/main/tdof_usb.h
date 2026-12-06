/* TDOF protocol over the ESP32-S3 USB-OTG port (Full-Speed host). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define TDOF_CMD_PING           0x0001u
#define TDOF_CMD_INFO           0x0002u
#define TDOF_CMD_SET_BRIGHTNESS 0x0003u
#define TDOF_CMD_FRAME_JPEG     0x0012u
#define TDOF_CMD_STATS          0x0021u
#define TDOF_CMD_RECT_JPEG      0x0024u
#define TDOF_CMD_WIDGET_DATA    0x0030u
#define TDOF_CMD_LAYOUT_SELECT  0x0031u
#define TDOF_CMD_RECT_RAW       0x0022u
#define TDOF_CMD_PRESENT        0x0023u

#define TDOF_FLAG_VSYNC         0x0002u
#define TDOF_FLAG_HOLD          0x0004u
#define TDOF_RECT_BEGIN         0x0001u
#define TDOF_PRESENT_QUERY      0x0001u

/* Native framebuffer: 544 columns (462 visible) x 1920 rows, 2 bytes per pixel */
#define TDOF_FB_W 544
#define TDOF_FB_H 1920
#define TDOF_FB_BYTES (TDOF_FB_W * TDOF_FB_H * 2)

/* Bulk OUT chunk: 16 full native rows, a multiple of both 64 and 512 */
#define TDOF_CHUNK (16 * TDOF_FB_W * 2)

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t cmd;
    uint16_t status;
    uint32_t seq;
    uint32_t val[4];
    char fw_ver[16];
    uint32_t capabilities;
    uint8_t reserved[16];
} tdof_reply_t;

/* Fills `dst` with the next `len` payload bytes. Returns false to abort. */
typedef bool (*tdof_fill_fn)(void *ctx, uint8_t *dst, size_t len);

esp_err_t tdof_usb_start(void);
bool tdof_connected(void);
/* Blocks until a display is attached or timeout. */
bool tdof_wait_device(uint32_t timeout_ms);
/* Drop the device after an error; it is reopened when it re-enumerates. */
void tdof_recover(void);

/* One command transaction. payload_len must be a multiple of 512. */
esp_err_t tdof_transact(uint16_t cmd, uint16_t flags, const uint32_t args[4],
                        uint32_t payload_len, tdof_fill_fn fill, void *ctx,
                        tdof_reply_t *reply);

/* Inline data follows the command arguments. Extra reply bytes are read before
 * releasing the USB mutex. The length in reply.val[0] must fit the buffer. */
esp_err_t tdof_transact_extra(uint16_t cmd, uint16_t flags, const uint32_t args[4],
                             uint32_t payload_len, tdof_fill_fn fill, void *ctx,
                             const void *inline_data, size_t inline_len,
                             tdof_reply_t *reply, uint8_t *extra, size_t extra_capacity);

typedef struct {
    uint32_t transactions, errors, enum_retries;
    uint64_t out_bytes;
    char last_error[64];
    char fw[17];
    uint32_t caps;
} tdof_usb_stats_t;
void tdof_usb_get_stats(tdof_usb_stats_t *out);
