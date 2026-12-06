/* Host unit tests for the boot rescue policy (boot_ab.c) and the settings log
 * (settings.c), run against a simulated 2 MiB NOR flash.
 *
 *   python firmware/tests/run_host_tests.py
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "boot_ab.h"
#include "gp328xxa_regs.h"
#include "settings.h"
#include "spiflash.h"

/* ---------------- Simulated NOR flash ---------------- */
#define FLASH_SIZE 0x200000u
static uint8_t g_flash[FLASH_SIZE];
static int g_program_budget = -1; /* bytes left before a simulated power cut (-1 = unlimited) */
static jmp_buf g_reboot;
static int g_went_stock;

void spiflash_init(void) {}
int spiflash_read_jedec(uint8_t out[3]) { out[0] = 0x85; out[1] = 0x60; out[2] = 0x15; return 0; }
int spiflash_read(uint32_t addr, uint8_t *buf, uint32_t len) {
    if (addr + len > FLASH_SIZE) return -1;
    memcpy(buf, &g_flash[addr], len);
    return 0;
}
int spiflash_erase_4k(uint32_t addr) {
    if (addr < FLASH_APP1_ADDR || addr >= 0x1FD000u || (addr & 0xFFFu)) return -10;
    memset(&g_flash[addr], 0xFF, 4096);
    return 0;
}
int spiflash_program(uint32_t addr, const uint8_t *data, uint32_t len) {
    if (addr < FLASH_APP1_ADDR || addr + len > 0x1FD000u) return -10;
    for (uint32_t i = 0; i < len; ++i) {
        if (g_program_budget == 0) longjmp(g_reboot, 2); /* power cut mid-write */
        if (g_program_budget > 0) g_program_budget--;
        g_flash[addr + i] &= data[i]; /* NOR can only clear bits */
    }
    return 0;
}

void uart1_init(void) {}
void uart1_putc(char c) { (void)c; }
void uart1_puts(const char *s) { (void)s; }
void uart1_put_hex8(uint8_t v) { (void)v; }
void uart1_put_hex32(uint32_t v) { (void)v; }
void uart1_put_u32(uint32_t v) { (void)v; }
void delay_ms(uint32_t ms) { (void)ms; }
uint32_t arm_control(void) { return 0; }
void arm_drain_writes(void) {}
void soc_watchdog_reboot(void) {
    /* boot_ab_switch_to_stock erases the UPDATE_ALLOK flag before rebooting */
    g_went_stock = g_flash[FLASH_UPDATE_FLAG_ADDR] == 0xFF;
    longjmp(g_reboot, 1);
}

/* ---------------- Helpers ---------------- */
static int g_failures;
#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } } while (0)

static void factory_reset(void) {
    memset(g_flash, 0xFF, sizeof(g_flash));
    /* An installed AppPart1 with the bootloader flag set, as after SELF_OTA. */
    CHECK(boot_ab_set_custom_active(76u) == 0);
    g_program_budget = -1;
}

typedef enum { BOOT_RAN, BOOT_STOCK } boot_result_t;

/* One power-on: load settings, enter boot_ab, reset settings on a soft rescue,
 * then either confirm (healthy run past the auto-confirm point) or lose power.
 */
static boot_result_t power_on(int confirm, boot_ab_info_t *out) {
    boot_ab_info_t ab;
    memset(&ab, 0, sizeof(ab));
    g_went_stock = 0;
    int rc = setjmp(g_reboot);
    if (rc == 1) {
        return g_went_stock ? BOOT_STOCK : BOOT_RAN;
    }
    settings_load();
    CHECK(boot_ab_enter(&ab, !settings_is_default()) == 0);
    if (ab.soft_rescue) {
        CHECK(settings_reset() == 0);
    }
    if (confirm) {
        CHECK(boot_ab_confirm_healthy(&ab) == 0);
    }
    if (out) *out = ab;
    return BOOT_RAN;
}

static void stock_is_selected(int expected) {
    CHECK((g_flash[FLASH_UPDATE_FLAG_ADDR] == 0xFF) == expected);
}

/* ---------------- Tests ---------------- */
static void test_fresh_image_confirm_then_trusted(void) {
    factory_reset();
    boot_ab_info_t ab;
    CHECK(power_on(1, &ab) == BOOT_RAN);
    CHECK(!ab.trusted);
    CHECK(power_on(1, &ab) == BOOT_RAN);
    CHECK(ab.trusted);
    stock_is_selected(0);
}

static void test_fresh_image_first_failure_goes_stock(void) {
    factory_reset();
    CHECK(power_on(0, NULL) == BOOT_RAN); /* never confirmed */
    CHECK(power_on(0, NULL) == BOOT_STOCK);
    stock_is_selected(1);
}

static void test_trusted_image_tolerates_two_interruptions(void) {
    factory_reset();
    CHECK(power_on(1, NULL) == BOOT_RAN);
    CHECK(power_on(0, NULL) == BOOT_RAN); /* PC cut USB power during POST */
    CHECK(power_on(0, NULL) == BOOT_RAN); /* cable bounced again */
    boot_ab_info_t ab;
    CHECK(power_on(1, &ab) == BOOT_RAN); /* tolerated, still trusted */
    CHECK(ab.trusted && !ab.soft_rescue);
    stock_is_selected(0);
}

static void test_trusted_image_three_interruptions_go_stock(void) {
    factory_reset();
    CHECK(power_on(1, NULL) == BOOT_RAN);
    CHECK(power_on(0, NULL) == BOOT_RAN);
    CHECK(power_on(0, NULL) == BOOT_RAN);
    CHECK(power_on(0, NULL) == BOOT_RAN);
    CHECK(power_on(0, NULL) == BOOT_STOCK); /* the deliberate "power-cycle four times" rescue */
    stock_is_selected(1);
}

static void test_bad_settings_are_reset_before_going_stock(void) {
    factory_reset();
    CHECK(power_on(1, NULL) == BOOT_RAN);
    settings_load();
    CHECK(settings_set(SETTINGS_KEY_REFRESH_MODE, SETTINGS_REFRESH_60HZ) == 0);
    CHECK(settings_save() == 0);
    /* 60 Hz boots hang three times */
    CHECK(power_on(0, NULL) == BOOT_RAN);
    CHECK(power_on(0, NULL) == BOOT_RAN);
    CHECK(power_on(0, NULL) == BOOT_RAN);
    boot_ab_info_t ab;
    CHECK(power_on(1, &ab) == BOOT_RAN); /* soft rescue: settings back to 48 Hz */
    CHECK(ab.soft_rescue);
    settings_load();
    CHECK(settings_get()->refresh_mode == SETTINGS_REFRESH_48HZ);
    stock_is_selected(0);
}

static void test_soft_rescue_then_failure_goes_stock(void) {
    factory_reset();
    CHECK(power_on(1, NULL) == BOOT_RAN);
    settings_load();
    CHECK(settings_set(SETTINGS_KEY_BOOT_BRIGHTNESS, 30u) == 0);
    CHECK(settings_save() == 0);
    CHECK(power_on(0, NULL) == BOOT_RAN);
    CHECK(power_on(0, NULL) == BOOT_RAN);
    CHECK(power_on(0, NULL) == BOOT_RAN);
    CHECK(power_on(0, NULL) == BOOT_RAN);  /* soft rescue, still hangs */
    CHECK(power_on(0, NULL) == BOOT_STOCK);
}

static void test_rotation_keeps_trust_and_failures(void) {
    factory_reset();
    for (int i = 0; i < 40; ++i) {
        CHECK(power_on(1, NULL) == BOOT_RAN);
    }
    boot_ab_info_t ab;
    CHECK(power_on(1, &ab) == BOOT_RAN);
    CHECK(ab.trusted);
    CHECK(ab.seq == 41u);
    /* Fill to the rotation point with two trailing failures, then rotate. */
    while (ab.slot_index != 14u) {
        CHECK(power_on(1, &ab) == BOOT_RAN);
    }
    CHECK(power_on(0, &ab) == BOOT_RAN); /* failures land right before rotation */
    CHECK(power_on(0, &ab) == BOOT_RAN);
    CHECK(power_on(0, &ab) == BOOT_RAN); /* tolerated (2 failures), rotates */
    CHECK(ab.trusted);
    CHECK(ab.slot_index == 3u);           /* trust record + 2 carried failures + this boot */
    CHECK(power_on(0, NULL) == BOOT_STOCK); /* the carried failures still count */
}

static void test_power_cut_while_writing_boot_record(void) {
    factory_reset();
    CHECK(power_on(1, NULL) == BOOT_RAN);
    for (int cut = 0; cut < 16; ++cut) {
        static uint8_t saved[FLASH_SIZE];
        memcpy(saved, g_flash, sizeof(saved));
        g_program_budget = cut;
        int rc = setjmp(g_reboot);
        if (rc == 0) {
            boot_ab_info_t ab;
            settings_load();
            (void)boot_ab_enter(&ab, 0);
        }
        g_program_budget = -1;
        /* After a torn record the next boot must still come up (tolerated or valid). */
        boot_ab_info_t ab;
        CHECK(power_on(1, &ab) == BOOT_RAN);
        memcpy(g_flash, saved, sizeof(saved));
    }
}

static void test_settings_roundtrip_and_validation(void) {
    factory_reset();
    CHECK(settings_load() == 0);
    CHECK(settings_is_default());
    CHECK(settings_set(SETTINGS_KEY_REFRESH_MODE, 3u) != 0);
    CHECK(settings_set(SETTINGS_KEY_BOOT_BRIGHTNESS, 101u) != 0);
    CHECK(settings_set(99u, 0u) != 0);
    CHECK(settings_set(SETTINGS_KEY_REFRESH_MODE, SETTINGS_REFRESH_55HZ) == 0);
    CHECK(settings_set(SETTINGS_KEY_IDLE_TIMEOUT_MS, 0u) == 0);
    CHECK(settings_save() == 0);
    CHECK(settings_load() == 1);
    CHECK(settings_get()->refresh_mode == SETTINGS_REFRESH_55HZ);
    CHECK(settings_get()->idle_timeout_ms == 0u);
    CHECK(!settings_is_default());
}

static void test_settings_log_wraps(void) {
    factory_reset();
    settings_load();
    for (uint32_t i = 0; i < 300u; ++i) {
        CHECK(settings_set(SETTINGS_KEY_BOOT_BRIGHTNESS, i % 101u) == 0);
        CHECK(settings_save() == 0);
        settings_load();
        CHECK(settings_get()->boot_brightness == i % 101u);
    }
}

static void test_settings_torn_write_keeps_previous(void) {
    for (int cut = 0; cut < 32; ++cut) {
        factory_reset();
        settings_load();
        CHECK(settings_set(SETTINGS_KEY_REFRESH_MODE, SETTINGS_REFRESH_55HZ) == 0);
        CHECK(settings_save() == 0);
        CHECK(settings_set(SETTINGS_KEY_REFRESH_MODE, SETTINGS_REFRESH_60HZ) == 0);
        g_program_budget = cut;
        if (setjmp(g_reboot) == 0) {
            (void)settings_save();
        }
        g_program_budget = -1;
        settings_load();
        CHECK(settings_get()->refresh_mode == SETTINGS_REFRESH_55HZ);
        /* The log stays writable after the torn record. */
        CHECK(settings_set(SETTINGS_KEY_REFRESH_MODE, SETTINGS_REFRESH_48HZ) == 0);
        CHECK(settings_save() == 0);
        settings_load();
        CHECK(settings_get()->refresh_mode == SETTINGS_REFRESH_48HZ);
    }
}

static void test_settings_stay_out_of_image_area(void) {
    CHECK(FLASH_SETTINGS_ADDR >= FLASH_APP1_ADDR + FLASH_APP1_IMAGE_MAX);
    CHECK(FLASH_SETTINGS_ADDR + 0x1000u <= FLASH_APP1_ADDR + 0x100000u);
    CHECK(FLASH_SCENE_ADDR >= FLASH_APP1_ADDR + FLASH_APP1_IMAGE_MAX);
}

#define RUN(t) do { fprintf(stderr, "- %s\n", #t); t(); } while (0)

int main(void) {
    RUN(test_fresh_image_confirm_then_trusted);
    RUN(test_fresh_image_first_failure_goes_stock);
    RUN(test_trusted_image_tolerates_two_interruptions);
    RUN(test_trusted_image_three_interruptions_go_stock);
    RUN(test_bad_settings_are_reset_before_going_stock);
    RUN(test_soft_rescue_then_failure_goes_stock);
    RUN(test_rotation_keeps_trust_and_failures);
    RUN(test_power_cut_while_writing_boot_record);
    RUN(test_settings_roundtrip_and_validation);
    RUN(test_settings_log_wraps);
    RUN(test_settings_torn_write_keeps_previous);
    RUN(test_settings_stay_out_of_image_area);
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("boot/settings host tests: all passed\n");
    return 0;
}
