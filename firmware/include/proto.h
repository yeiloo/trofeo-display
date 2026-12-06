#ifndef TROFEO_PROTO_H
#define TROFEO_PROTO_H

#include <stdint.h>
#include "boot_ab.h"

/* Trofeo Display Open Firmware (TDOF) Custom High-Speed USB Protocol */

#define TDOF_CMD_MAGIC      0x464F4454u /* "TDOF" */
#define TDOF_REPLY_MAGIC    0x524F4454u /* "TDOR" */

#define TDOF_CMD_PING            0x0001u
#define TDOF_CMD_INFO            0x0002u
#define TDOF_CMD_SET_BRIGHTNESS  0x0003u
#define TDOF_CMD_SET_DISPLAY_CFG 0x0004u
#define TDOF_CMD_GET_CONFIG      0x0005u
#define TDOF_CMD_SET_CONFIG      0x0006u
#define TDOF_CMD_BULK_BENCH      0x0010u
#define TDOF_CMD_FRAME_RAW       0x0011u
#define TDOF_CMD_FRAME_JPEG      0x0012u
#define TDOF_CMD_TEST_PATTERN    0x0013u
#define TDOF_CMD_FILL            0x0014u
#define TDOF_CMD_READ_MEM        0x0020u
#define TDOF_CMD_STATS           0x0021u
#define TDOF_CMD_RECT_RAW        0x0022u
#define TDOF_CMD_IN_TEST         0x0025u /* diagnostic: Bulk IN pattern of arg0 bytes */
#define TDOF_CMD_PRESENT         0x0023u
#define TDOF_CMD_RECT_JPEG       0x0024u
#define TDOF_CMD_WIDGET_DATA     0x0030u
#define TDOF_CMD_LAYOUT_SELECT   0x0031u
#define TDOF_CMD_CONFIRM_BOOT    0x00F0u
#define TDOF_CMD_REBOOT_STOCK    0x00F1u
#define TDOF_CMD_SELF_OTA        0x00F2u
#define TDOF_CMD_REBOOT          0x00F3u

#define TDOF_STATUS_OK           0x0000u
#define TDOF_STATUS_BAD_MAGIC    0x0001u
#define TDOF_STATUS_BAD_CMD      0x0002u
#define TDOF_STATUS_BAD_ARG      0x0003u
#define TDOF_STATUS_DMA_ERR      0x0004u
#define TDOF_STATUS_FLASH_ERR    0x0005u
#define TDOF_STATUS_CHECKSUM_ERR 0x0006u
#define TDOF_STATUS_JPEG_ERR     0x0007u
#define TDOF_CAP_FRAME_JPEG      0x00000001u
#define TDOF_CAP_READ_MEM        0x00000002u
#define TDOF_CAP_STATS           0x00000004u
#define TDOF_CAP_RECT_RAW        0x00000008u
#define TDOF_CAP_RECT_JPEG       0x00000010u
#define TDOF_CAP_TRIPLE_BUF      0x00000020u
#define TDOF_CAP_DASHBOARD       0x00000040u
#define TDOF_CAP_USB_FS          0x00000080u
#define TDOF_CAP_CONFIG          0x00000100u /* GET/SET_CONFIG, REBOOT, auto-confirm */
#define TDOF_CAP_API_V1          0x00000200u /* public API v1 (docs/USB_PROTOCOL.md), EP0 0x54 re-attach */
#define TDOF_JPEG_MAX_BYTES      0x00080000u

/* Command flags */
#define TDOF_FRAME_FLAG_CHECKSUM       0x0001u
#define TDOF_FRAME_FLAG_VSYNC          0x0002u
#define TDOF_FRAME_FLAG_HOLD           0x0004u /* Keep this static frame until next frame or USB disconnect */
#define TDOF_STATS_FLAG_RESET          0x0001u /* Clear frame counters after a complete snapshot */
#define TDOF_RECT_FLAG_BEGIN           0x0001u
#define TDOF_PRESENT_FLAG_QUERY        0x0001u
#define TDOF_CONFIG_FLAG_PERSIST       0x0001u /* SET_CONFIG: also append to the settings log */

/* GET_CONFIG val3 boot-state bits */
#define TDOF_BOOT_CONFIRMED            0x0001u
#define TDOF_BOOT_TRUSTED              0x0002u
#define TDOF_BOOT_SOFT_RESCUED         0x0004u

#define TDOF_CFG_FLAG_SET_IDLE_TIMEOUT 0x0001u /* Apply arg2 as stream idle standby timeout in ms (0 = disabled) */
#define TDOF_CFG_FLAG_IDLE_ONLY        0x0002u /* Only update idle timeout; keep target_fps & pixel format */

#ifdef TDOF_USB_DIAG
#define FW_VERSION_STR                 "TDOF-DISP-UD2" /* USB diagnostic build v2, not for release */
#else
#define FW_VERSION_STR                 "TDOF-DISP-1.2"
#endif
/* USB recovery after a Bulk IN the host gave up on (0.13). */
#define TDOF_USB_REATTACH_OFF_MS       300u
#define TDOF_USB_REENUM_MS             5000u
#define TDOF_USB_TRIAL_MS              10000u /* host-requested init variant must configure */
/* Enumeration watchdog (1.2). A host that resets the bus but never gets a SETUP
 * through (or keeps resetting without configuring) leaves the controller stuck until
 * the display is power-cycled (direct ESP32-S3 link, display powered first or both
 * rebooted together). Re-attach after TDOF_USB_ENUM_NOSETUP_MS without a SETUP, or
 * after TDOF_USB_ENUM_MAX_RESETS bus resets without SET_CONFIGURATION; after
 * TDOF_USB_ENUM_MAX_KICKS re-attaches in a row a confirmed image reboots.
 */
#define TDOF_USB_ENUM_NOSETUP_MS       1000u
#define TDOF_USB_ENUM_MAX_RESETS       4u
#define TDOF_USB_ENUM_MAX_KICKS        3u
#define TDOF_AUTO_CONFIRM_MS           3000u  /* trusted image: healthy after 3 s in the main loop */
#define TDOF_DEFAULT_IDLE_TIMEOUT_MS   5000u
#define TDOF_MAX_IDLE_TIMEOUT_MS       3600000u

/* Uncached DDR staging windows in Section 1 (0x00100000..0x001FEFFF) and OTA reuse of FB2. */
#define DDR_JPEG_ADDR         0x00100000u
#define DDR_RECT_SCRATCH_ADDR 0x00180000u
#define DDR_RECT_SCRATCH_BYTES 0x0007C000u
#define DDR_OTA_ADDR          0x00600000u
#define DDR_OTA_MAX_BYTES     0x00080000u /* = FLASH_APP1_IMAGE_MAX */

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t cmd;
    uint16_t flags;
    uint32_t seq;
    uint32_t payload_len;
    uint32_t arg0;
    uint32_t arg1;
    uint32_t arg2;
    uint32_t arg3;
    uint8_t  inline_data[480];
} tdof_cmd_t;

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t cmd;
    uint16_t status;
    uint32_t seq;
    uint32_t val0;
    uint32_t val1;
    uint32_t val2;
    uint32_t val3;
    char     fw_ver[16];
    uint32_t capabilities;
    uint32_t usb_in_failures; /* 0.13: Bulk IN sends aborted since boot */
    uint32_t usb_reattaches;  /* 0.13: USB re-attaches since boot (0.14: incl. host-requested) */
    uint8_t  reserved[8];
} tdof_reply_t;

_Static_assert(sizeof(tdof_reply_t) == 64, "TDOR reply is one 64-byte packet");

/* Run the custom USB protocol loop.
 * If host sends CMD_REBOOT_STOCK or if no host command arrives within idle_rescue_ms
 * (when idle_rescue_ms > 0 and boot not yet confirmed), switches safely back to Stock App0.
 * A trusted image confirms its own boot after auto_confirm_ms of healthy running.
 */
void proto_run_loop(boot_ab_info_t *ab, uint32_t idle_rescue_ms, uint32_t auto_confirm_ms);

#endif /* TROFEO_PROTO_H */
