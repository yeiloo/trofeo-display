#ifndef TROFEO_SETTINGS_H
#define TROFEO_SETTINGS_H

#include <stdint.h>

/* Persistent runtime settings.
 *
 * Stored as an append-only log of 32-byte CRC-protected records in the 4 KiB
 * sector at FLASH_SETTINGS_ADDR (the tail of the AppPart1 slot, outside the
 * 512 KiB image area). The newest valid record wins. A torn write fails its
 * CRC and the previous record stays in effect. An erased sector means
 * defaults, which are always the stock-safe values (48 Hz).
 */

#define SETTINGS_KEY_REFRESH_MODE    1u /* 0 = 48 Hz (stock), 1 = 55 Hz, 2 = 60 Hz */
#define SETTINGS_KEY_BOOT_BRIGHTNESS 2u /* 0..100 % */
#define SETTINGS_KEY_IDLE_TIMEOUT_MS 3u /* 0 disables the standby fallback */
#define SETTINGS_KEY_IN_PACKET       4u /* runtime only: Bulk IN packet limit, see usbd.h */

#define SETTINGS_REFRESH_48HZ        0u
#define SETTINGS_REFRESH_55HZ        1u
#define SETTINGS_REFRESH_60HZ        2u
#define SETTINGS_REFRESH_MAX         SETTINGS_REFRESH_60HZ

typedef struct {
    uint8_t  refresh_mode;
    uint8_t  boot_brightness;
    uint32_t idle_timeout_ms;
} settings_t;

/* Load the newest valid record, or defaults. Returns 1 if a record was found. */
int settings_load(void);

/* The settings that are in effect for this boot. */
const settings_t *settings_get(void);

/* 1 when the loaded settings equal the defaults (nothing to reset in a rescue). */
int settings_is_default(void);

/* Validate and apply one key to the in-memory copy. Returns 0 on success, -1 on a bad key/value. */
int settings_set(uint32_t key, uint32_t value);

/* Replace the in-memory copy (used to undo a validated, non-persisted change). */
void settings_restore(const settings_t *s);

/* Read back one key from the in-memory copy. Returns 0 on success. */
int settings_value(uint32_t key, uint32_t *out_value);

/* Append the in-memory copy to flash. Returns 0 on success. */
int settings_save(void);

/* Erase the sector so the next boot uses defaults, and reset the in-memory copy. */
int settings_reset(void);

#endif /* TROFEO_SETTINGS_H */
