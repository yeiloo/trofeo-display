/* Trofeo Vision 9.16" Open Firmware (Custom High-Speed USB 2.0 HS Communication) */

#include <stdint.h>
#include "boot_ab.h"
#include "cache.h"
#include "dashboard.h"
#include "display.h"
#include "gp328xxa_regs.h"
#include "profile.h"
#include "proto.h"
#include "pwm_bl.h"
#include "settings.h"
#include "spiflash.h"
#include "uart.h"
#include "usbd.h"

int main(void) {
    /* Reset prelude: mask VIC and disable watchdog */
    R_VIC_RESET_PREP = 1u;
    R_WDT_CTRL = 0u;

    uart1_init();
    backlight_init();
    profile_clock_init();
    spiflash_init();

    uart1_puts("\n=== Trofeo Open FW " FW_VERSION_STR " ===\n");

    uint8_t jedec[3] = {0, 0, 0};
    spiflash_read_jedec(jedec);
    uart1_puts("[SPI0] JEDEC: ");
    uart1_put_hex8(jedec[0]);
    uart1_putc(' ');
    uart1_put_hex8(jedec[1]);
    uart1_putc(' ');
    uart1_put_hex8(jedec[2]);
    uart1_puts("\n");

    /* Anti-brick A/B boot state machine (auto-rescues on incomplete/double-power-cycle boot) */
    int stored = settings_load();
    boot_ab_info_t ab;
    if (boot_ab_enter(&ab, !settings_is_default()) != 0) {
        uart1_puts("[BOOT_AB] Init failed -> falling back to Stock App0\n");
        boot_ab_switch_to_stock();
    }
    if (ab.soft_rescue) {
        (void)settings_reset();
        stored = 0;
    }
    uart1_puts(stored ? "[SETTINGS] Loaded from flash\n" : "[SETTINGS] Defaults\n");
    cache_init();

    uart1_puts("[BOOT_AB] Active slot=App1, seq=");
    uart1_put_u32(ab.seq);
    uart1_puts(", sectors=");
    uart1_put_u32(ab.app1_sectors);
    uart1_puts("\n");

    /* Autonomous MIPI DSI + JD9365DA + PPU/TFT2 bring-up & boot test pattern */
    display_init(settings_get()->boot_brightness, settings_get()->refresh_mode);
    dashboard_init();

    /* Start bare-metal USB 2.0 HS WinUSB stack */
    usbd_init();

    /* Run the protocol loop. Trusted images confirm themselves after TDOF_AUTO_CONFIRM_MS;
     * a fresh image waits for the host and falls back to stock after 60 s of silence.
     */
    proto_run_loop(&ab, 60000u, TDOF_AUTO_CONFIRM_MS);
    return 0;
}
