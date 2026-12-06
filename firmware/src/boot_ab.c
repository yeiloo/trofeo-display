#include "boot_ab.h"
#include "gp328xxa_regs.h"
#include "pwm_bl.h"
#include "spiflash.h"
#include "uart.h"

#define BOOT_AB_MAGIC       0x54524142u /* "TRAB" */
#define BOOT_AB_SLOT_COUNT  16u
#define BOOT_AB_SLOT_SIZE   256u
#define BOOT_AB_HEALTH_OFF  16u

typedef struct {
    uint32_t magic;
    uint32_t seq;
    uint32_t app1_sectors;
    uint32_t header_sum; /* simple sum of magic + seq + app1_sectors */
    uint8_t  health;     /* 0xFF = rescue armed (unconfirmed), 0x00 = confirmed healthy */
    uint8_t  reserved[3];
} boot_ab_slot_t;

static const char UPDATE_ALLOK_MAGIC[13] = "UPDATE_ALLOK";

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void write_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static int mem_eq(const uint8_t *a, const char *b, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        if (a[i] != (uint8_t)b[i]) {
            return 0;
        }
    }
    return 1;
}

uint32_t boot_ab_read_update_flag_sectors(void) {
    uint8_t hdr[24];
    if (spiflash_read(FLASH_UPDATE_FLAG_ADDR, hdr, sizeof(hdr)) != 0) {
        return 0u;
    }
    if (!mem_eq(hdr, UPDATE_ALLOK_MAGIC, 12u)) {
        return 0u;
    }
    return read_le32(&hdr[16]);
}

int boot_ab_set_custom_active(uint32_t sectors) {
    uint8_t page[32];
    for (uint32_t i = 0; i < sizeof(page); ++i) {
        page[i] = 0xFFu;
    }
    /* Bootloader UPDATE_ALLOK flag page layout:
     *   [0..12]  "UPDATE_ALLOK\0"
     *   [16..19] LE32 sectors
     *   [20..21] LE16 sum(page[0..19])
     */
    for (uint32_t i = 0; i < 13u; ++i) {
        page[i] = (uint8_t)UPDATE_ALLOK_MAGIC[i];
    }
    write_le32(&page[16], sectors);

    uint16_t sum = 0u;
    for (uint32_t i = 0; i < 20u; ++i) {
        sum = (uint16_t)(sum + page[i]);
    }
    page[20] = (uint8_t)(sum & 0xFFu);
    page[21] = (uint8_t)((sum >> 8) & 0xFFu);

    if (spiflash_erase_4k(FLASH_UPDATE_FLAG_ADDR) != 0) {
        return -1;
    }
    if (spiflash_program(FLASH_UPDATE_FLAG_ADDR, page, sizeof(page)) != 0) {
        return -2;
    }

    uint8_t verify[32];
    if (spiflash_read(FLASH_UPDATE_FLAG_ADDR, verify, sizeof(verify)) != 0) {
        return -3;
    }
    for (uint32_t i = 0; i < sizeof(page); ++i) {
        if (verify[i] != page[i]) {
            return -4;
        }
    }
    return 0;
}

int boot_ab_clear_state(void) {
    return spiflash_erase_4k(FLASH_STATE_ADDR);
}

void boot_ab_switch_to_stock(void) {
    uart1_puts("[BOOT_AB] Clearing 0x1C0000 state & erasing 0x1BF000 (UPDATE_ALLOK)...\n");
    (void)boot_ab_clear_state();

    for (uint32_t attempt = 0; attempt < 3u; ++attempt) {
        if (spiflash_erase_4k(FLASH_UPDATE_FLAG_ADDR) == 0) {
            uint8_t verify[4] = {0, 0, 0, 0};
            if (spiflash_read(FLASH_UPDATE_FLAG_ADDR, verify, 4u) == 0 &&
                verify[0] == 0xFFu && verify[1] == 0xFFu &&
                verify[2] == 0xFFu && verify[3] == 0xFFu) {
                uart1_puts("[BOOT_AB] 0x1BF000 verified FF FF FF FF. Rebooting into Stock App0...\n");
                delay_ms(50u);
                soc_watchdog_reboot();
            }
        }
        delay_ms(30u);
    }

    uart1_puts("[BOOT_AB] WARN: 0x1BF000 verify retry exhausted, forcing reboot...\n");
    delay_ms(50u);
    soc_watchdog_reboot();
}

static int slot_is_valid(const boot_ab_slot_t *s) {
    if (s->magic != BOOT_AB_MAGIC) {
        return 0;
    }
    uint32_t expected = (s->magic + s->seq + s->app1_sectors);
    return s->header_sum == expected;
}

static int slot_is_blank(const boot_ab_slot_t *s) {
    return s->magic == 0xFFFFFFFFu && s->seq == 0xFFFFFFFFu &&
           s->app1_sectors == 0xFFFFFFFFu && s->health == 0xFFu;
}

static int write_record(uint32_t slot, uint32_t seq, uint32_t sectors, int confirmed) {
    boot_ab_slot_t rec;
    rec.magic = BOOT_AB_MAGIC;
    rec.seq = seq;
    rec.app1_sectors = sectors;
    rec.header_sum = rec.magic + rec.seq + rec.app1_sectors;
    rec.health = confirmed ? 0x00u : 0xFFu;
    rec.reserved[0] = 0xFFu;
    rec.reserved[1] = 0xFFu;
    rec.reserved[2] = 0xFFu;
    /* An armed record leaves the health byte erased so it can be cleared in place later. */
    uint32_t len = confirmed ? sizeof(rec) : 16u;
    return spiflash_program(FLASH_STATE_ADDR + slot * BOOT_AB_SLOT_SIZE, (const uint8_t *)&rec, len);
}

int boot_ab_enter(boot_ab_info_t *out_info, int allow_soft_rescue) {
    uint32_t cur_sectors = boot_ab_read_update_flag_sectors();

    /* Scan 16 wear-leveled slots in 0x1C0000 to locate latest valid record */
    int last_valid_idx = -1;
    boot_ab_slot_t last_valid;
    int first_blank_idx = -1;
    int trusted = 0;
    uint32_t fails = 0u; /* trailing boots that never confirmed */

    for (uint32_t i = 0; i < BOOT_AB_SLOT_COUNT; ++i) {
        boot_ab_slot_t s;
        uint32_t addr = FLASH_STATE_ADDR + i * BOOT_AB_SLOT_SIZE;
        if (spiflash_read(addr, (uint8_t *)&s, sizeof(s)) != 0) {
            return -1;
        }
        if (slot_is_valid(&s)) {
            last_valid_idx = (int)i;
            last_valid = s;
            if (s.health == 0x00u) {
                trusted = 1;
                fails = 0u;
            } else {
                fails++;
            }
        } else if (slot_is_blank(&s)) {
            if (first_blank_idx < 0) {
                first_blank_idx = (int)i;
            }
            break;
        }
    }

    /* Rescue policy for boots that never confirmed (crash, hang or a power cut):
     *  - untrusted image (fresh OTA): the first failure rescues;
     *  - trusted image: two failures are tolerated (PCs cut USB power while booting, and
     *    plugging a cable can bounce power twice), the third rescues. 1.0 only had one:
     *    a 1.7 s and a 5 s boot while re-plugging an OTG cable sent it back to stock.
     * A rescue first resets non-default settings; with default settings it returns to stock.
     */
    int soft_rescue = 0;
    uint32_t limit = trusted ? 3u : 1u;
    if (fails >= limit) {
        uart1_puts("[BOOT_AB] RESCUE TRIGGERED! ");
        uart1_put_u32(fails);
        uart1_puts(" unconfirmed boot(s) up to seq=");
        uart1_put_u32(last_valid.seq);
        uart1_puts(trusted ? " (trusted image).\n" : " (untrusted image).\n");
        if (!allow_soft_rescue || fails > limit) {
            boot_ab_switch_to_stock(); /* Does not return */
        }
        uart1_puts("[BOOT_AB] Stored settings are non-default -> resetting them and retrying.\n");
        soft_rescue = 1;
    } else if (fails) {
        uart1_puts("[BOOT_AB] Previous boot(s) interrupted; tolerated for a trusted image.\n");
    }

    /* Determine next sequence number and slot index */
    uint32_t next_seq = (last_valid_idx >= 0) ? (last_valid.seq + 1u) : 1u;
    uint32_t next_slot = 0u;
    if (first_blank_idx >= 0) {
        next_slot = (uint32_t)first_blank_idx;
    } else {
        /* Sector full (all 16 slots used) or corrupt -> erase and start at slot 0.
         * Carry the trust marker and the trailing failures across.
         */
        uart1_puts("[BOOT_AB] Rotating 0x1C0000 state sector...\n");
        if (spiflash_erase_4k(FLASH_STATE_ADDR) != 0) {
            return -2;
        }
        if (last_valid_idx >= 0) {
            uint32_t seq = last_valid.seq - fails;
            if (trusted) {
                if (write_record(next_slot++, seq, last_valid.app1_sectors, 1) != 0) {
                    return -3;
                }
            }
            for (uint32_t i = 0; i < fails; ++i) {
                if (write_record(next_slot++, ++seq, last_valid.app1_sectors, 0) != 0) {
                    return -3;
                }
            }
        }
    }

    /* Write new armed record (health = 0xFF so a crash/power-cut before confirm triggers rescue!) */
    if (write_record(next_slot, next_seq, cur_sectors, 0) != 0) {
        return -3;
    }

    if (out_info) {
        out_info->seq = next_seq;
        out_info->app1_sectors = cur_sectors;
        out_info->slot_index = next_slot;
        out_info->confirmed = 0u;
        out_info->trusted = (uint8_t)trusted;
        out_info->soft_rescue = (uint8_t)soft_rescue;
    }
    return 0;
}

int boot_ab_confirm_healthy(boot_ab_info_t *info) {
    if (!info || info->confirmed) {
        return 0;
    }
    /* In-place NOR bit clear (0xFF -> 0x00) at slot + 16: ZERO sector erase needed! */
    uint32_t health_addr = FLASH_STATE_ADDR + info->slot_index * BOOT_AB_SLOT_SIZE + BOOT_AB_HEALTH_OFF;
    uint8_t ok_byte = 0x00u;
    if (spiflash_program(health_addr, &ok_byte, 1u) != 0) {
        return -1;
    }
    uint8_t check = 0xFFu;
    if (spiflash_read(health_addr, &check, 1u) != 0 || check != 0x00u) {
        return -2;
    }
    info->confirmed = 1u;
    return 0;
}
