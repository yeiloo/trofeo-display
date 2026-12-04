#include "settings.h"
#include "display.h"
#include "gp328xxa_regs.h"
#include "proto.h"
#include "spiflash.h"

#define SETTINGS_MAGIC        0x54455354u /* "TSET" */
#define SETTINGS_VERSION      1u
#define SETTINGS_RECORD_SIZE  32u
#define SETTINGS_SECTOR_SIZE  4096u
#define SETTINGS_RECORD_COUNT (SETTINGS_SECTOR_SIZE / SETTINGS_RECORD_SIZE)

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t seq;
    uint16_t version;
    uint8_t  refresh_mode;
    uint8_t  boot_brightness;
    uint32_t idle_timeout_ms;
    uint8_t  reserved[12];
    uint32_t crc;
} settings_record_t;

_Static_assert(sizeof(settings_record_t) == SETTINGS_RECORD_SIZE, "settings record size");

static const settings_t k_defaults = {
    .refresh_mode = SETTINGS_REFRESH_48HZ,
    .boot_brightness = DISP_BOOT_BRIGHTNESS,
    .idle_timeout_ms = TDOF_DEFAULT_IDLE_TIMEOUT_MS,
};

static settings_t g_settings = {
    .refresh_mode = SETTINGS_REFRESH_48HZ,
    .boot_brightness = DISP_BOOT_BRIGHTNESS,
    .idle_timeout_ms = TDOF_DEFAULT_IDLE_TIMEOUT_MS,
};
static uint32_t g_last_seq;
static int g_next_slot; /* -1 = sector full */

static uint32_t crc32(const uint8_t *data, uint32_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (uint32_t bit = 0; bit < 8u; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

static int record_is_blank(const settings_record_t *r) {
    const uint8_t *p = (const uint8_t *)r;
    for (uint32_t i = 0; i < sizeof(*r); ++i) {
        if (p[i] != 0xFFu) {
            return 0;
        }
    }
    return 1;
}

static int valid_values(uint32_t refresh, uint32_t brightness, uint32_t idle) {
    return refresh <= SETTINGS_REFRESH_MAX && brightness <= 100u && idle <= TDOF_MAX_IDLE_TIMEOUT_MS;
}

static int record_is_valid(const settings_record_t *r) {
    return r->magic == SETTINGS_MAGIC && r->version == SETTINGS_VERSION &&
           r->crc == crc32((const uint8_t *)r, sizeof(*r) - 4u) &&
           valid_values(r->refresh_mode, r->boot_brightness, r->idle_timeout_ms);
}

int settings_load(void) {
    g_settings = k_defaults;
    g_last_seq = 0u;
    g_next_slot = -1;
    int found = 0;
    for (uint32_t i = 0; i < SETTINGS_RECORD_COUNT; ++i) {
        settings_record_t r;
        if (spiflash_read(FLASH_SETTINGS_ADDR + i * SETTINGS_RECORD_SIZE, (uint8_t *)&r, sizeof(r)) != 0) {
            g_settings = k_defaults;
            return 0;
        }
        if (record_is_blank(&r)) {
            g_next_slot = (int)i;
            break;
        }
        /* A torn or corrupt record is skipped; later valid records still count. */
        if (record_is_valid(&r) && (!found || r.seq > g_last_seq)) {
            g_settings.refresh_mode = r.refresh_mode;
            g_settings.boot_brightness = r.boot_brightness;
            g_settings.idle_timeout_ms = r.idle_timeout_ms;
            g_last_seq = r.seq;
            found = 1;
        }
    }
    return found;
}

const settings_t *settings_get(void) {
    return &g_settings;
}

int settings_is_default(void) {
    return g_settings.refresh_mode == k_defaults.refresh_mode &&
           g_settings.boot_brightness == k_defaults.boot_brightness &&
           g_settings.idle_timeout_ms == k_defaults.idle_timeout_ms;
}

int settings_set(uint32_t key, uint32_t value) {
    switch (key) {
    case SETTINGS_KEY_REFRESH_MODE:
        if (value > SETTINGS_REFRESH_MAX) {
            return -1;
        }
        g_settings.refresh_mode = (uint8_t)value;
        return 0;
    case SETTINGS_KEY_BOOT_BRIGHTNESS:
        if (value > 100u) {
            return -1;
        }
        g_settings.boot_brightness = (uint8_t)value;
        return 0;
    case SETTINGS_KEY_IDLE_TIMEOUT_MS:
        if (value > TDOF_MAX_IDLE_TIMEOUT_MS) {
            return -1;
        }
        g_settings.idle_timeout_ms = value;
        return 0;
    default:
        return -1;
    }
}

void settings_restore(const settings_t *s) {
    g_settings = *s;
}

int settings_value(uint32_t key, uint32_t *out_value) {
    switch (key) {
    case SETTINGS_KEY_REFRESH_MODE:
        *out_value = g_settings.refresh_mode;
        return 0;
    case SETTINGS_KEY_BOOT_BRIGHTNESS:
        *out_value = g_settings.boot_brightness;
        return 0;
    case SETTINGS_KEY_IDLE_TIMEOUT_MS:
        *out_value = g_settings.idle_timeout_ms;
        return 0;
    default:
        return -1;
    }
}

int settings_save(void) {
    settings_record_t r;
    uint8_t *p = (uint8_t *)&r;
    for (uint32_t i = 0; i < sizeof(r); ++i) {
        p[i] = 0xFFu;
    }
    r.magic = SETTINGS_MAGIC;
    r.seq = g_last_seq + 1u;
    r.version = SETTINGS_VERSION;
    r.refresh_mode = g_settings.refresh_mode;
    r.boot_brightness = g_settings.boot_brightness;
    r.idle_timeout_ms = g_settings.idle_timeout_ms;
    r.crc = crc32(p, sizeof(r) - 4u);

    if (g_next_slot < 0) {
        if (spiflash_erase_4k(FLASH_SETTINGS_ADDR) != 0) {
            return -1;
        }
        g_next_slot = 0;
    }
    uint32_t addr = FLASH_SETTINGS_ADDR + (uint32_t)g_next_slot * SETTINGS_RECORD_SIZE;
    if (spiflash_program(addr, p, sizeof(r)) != 0) {
        return -2;
    }
    settings_record_t check;
    if (spiflash_read(addr, (uint8_t *)&check, sizeof(check)) != 0 || !record_is_valid(&check) ||
        check.seq != r.seq) {
        /* Leave this slot behind; the next save goes to a fresh slot or a fresh sector. */
        g_next_slot = (g_next_slot + 1 < (int)SETTINGS_RECORD_COUNT) ? g_next_slot + 1 : -1;
        return -3;
    }
    g_last_seq = r.seq;
    g_next_slot = (g_next_slot + 1 < (int)SETTINGS_RECORD_COUNT) ? g_next_slot + 1 : -1;
    return 0;
}

int settings_reset(void) {
    g_settings = k_defaults;
    g_last_seq = 0u;
    g_next_slot = 0;
    return spiflash_erase_4k(FLASH_SETTINGS_ADDR);
}
