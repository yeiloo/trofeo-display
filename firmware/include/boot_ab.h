#ifndef TROFEO_BOOT_AB_H
#define TROFEO_BOOT_AB_H

#include <stdint.h>

/* Software A/B Dual-Firmware Switching & Anti-Brick Failsafe
 *
 * Flash layout (untouched stock App0 at 0x010200, Bootloader at 0x000200):
 *   - 0x0B2000: AppPart1 (1 MiB custom firmware slot)
 *   - 0x1BF000: Bootloader UPDATE_ALLOK flag sector (12B magic + u32 sectors + u16 sum)
 *   - 0x1C0000: Wear-leveled 16x256B BOOT_AB state log (double-power-cycle / crash rescue)
 */

typedef struct {
    uint32_t seq;          /* Monotonic custom-FW boot sequence number */
    uint32_t app1_sectors; /* Cached AppPart1 sector count (512 B units) */
    uint32_t slot_index;   /* Active slot (0..15) inside 0x1C0000 */
    uint8_t  confirmed;    /* 0 while rescue armed; 1 after boot_ab_confirm_healthy() */
    uint8_t  trusted;      /* 1 if this image has been confirmed on an earlier boot since its OTA */
    uint8_t  soft_rescue;  /* 1 if the previous boot failed and the caller must reset settings */
} boot_ab_info_t;

/* Initialize A/B state on boot:
 *  - Reads latest slot in 0x1C0000.
 *  - If the trailing boots were never confirmed healthy (1 for a fresh image, 3 for a trusted one):
 *      * with allow_soft_rescue != 0 (non-default settings are stored), continues booting
 *        and sets out_info->soft_rescue so the caller resets the settings first;
 *      * otherwise erases 0x1BF000 and reboots into untouched Stock App0 (does not return).
 *  - Records a new armed slot (health=0xFF) and populates *out_info.
 *  - out_info->trusted reports whether any earlier boot of this image was confirmed.
 *    SELF_OTA clears the log, so a freshly installed image starts untrusted.
 */
int boot_ab_enter(boot_ab_info_t *out_info, int allow_soft_rescue);

/* Disarm rescue for the current boot by clearing health byte (0xFF -> 0x00) in-place
 * without erasing the sector. Call once firmware is healthy (e.g. after 2-3 seconds).
 */
int boot_ab_confirm_healthy(boot_ab_info_t *info);

/* Reset the 0x1C0000 state sector cleanly (e.g. before entering a fresh test or stock switch). */
int boot_ab_clear_state(void);

/* Read current AppPart1 sector count from 0x1BF000 (returns 0 if UPDATE_ALLOK absent). */
uint32_t boot_ab_read_update_flag_sectors(void);

/* Write UPDATE_ALLOK flag + sector count to 0x1BF000 for the bootloader. */
int boot_ab_set_custom_active(uint32_t sectors);

/* Erase 0x1BF000 (verifying 0xFF readback) and immediately watchdog-reboot into Stock App0. */
void boot_ab_switch_to_stock(void);

#endif /* TROFEO_BOOT_AB_H */
