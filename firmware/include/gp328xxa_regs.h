#ifndef GP328XXA_REGS_H
#define GP328XXA_REGS_H

#include <stdint.h>

#define REG32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))

/* Verified Peripheral Base Addresses (GP328xxA / Trofeo Vision 9.16") */
#define GPIO_BASE        0xC0000000u
#define TIMER_PWM_BASE   0xC0020000u
#define UART1_BASE       0xC0070000u
#define SPI0_BASE        0xC0090000u
#define SPI1_BASE        0xC00A0000u
#define ROTATOR2_BASE    0xC0170000u
#define SYSCTRL_BASE     0xD0000000u
#define VIC_BASE         0xD0100000u
#define DDR_CTRL_BASE    0xD0200300u
#define DMA_BASE         0xD0300000u
#define PPU_TFT_BASE     0xD0500000u
#define JPEG_BASE        0xD0700000u
#define USBD_BASE        0xD1100000u
#define MIPI_DSI_BASE    0xD1500000u

/* Clocks (BootHeader sets CPU = 513 MHz, SYS = 171 MHz) */
#define SYSCLK_HZ        171000000u

/* GPIO Port Registers (port: 0=IOA, 1=IOB, 2=IOC, 3=IOD, 4=IOE, 5=IOF) */
#define GPIO_DATA(port)   REG32(GPIO_BASE + 0x0004u + ((uint32_t)(port) * 0x20u))
#define GPIO_DIR(port)    REG32(GPIO_BASE + 0x0008u + ((uint32_t)(port) * 0x20u))
#define GPIO_ATTRIB(port) REG32(GPIO_BASE + 0x000Cu + ((uint32_t)(port) * 0x20u))
#define GPIO_DRV(port)    REG32(GPIO_BASE + 0x0010u + ((uint32_t)(port) * 0x20u))

/* Pin encoding: (port << 4) | bit */
#define PIN_IOC4_LCD_PWR  0x24u
#define PIN_IOC5_LCD_RST  0x25u
#define PIN_IOD0_SPI0_CS  0x30u
#define PIN_IOE6_BL_EN    0x46u
#define PIN_IOE7_LCD_PWR  0x47u

/* PinMux / Function Select */
#define R_FUNPOS_MISC    REG32(GPIO_BASE + 0x0104u)
#define R_FUNPOS0        REG32(GPIO_BASE + 0x0108u)
#define R_FUNPOS1        REG32(GPIO_BASE + 0x010Cu)
#define R_FUNPOS2        REG32(GPIO_BASE + 0x0114u)
#define R_FUNPOS3        REG32(GPIO_BASE + 0x0118u)
#define R_IOSRSEL        REG32(GPIO_BASE + 0x0120u)

/* Timer / PWM7 (50 kHz hardware backlight, inverted duty) */
#define PWM7_CTRL        REG32(TIMER_PWM_BASE + 0x00E0u)
#define PWM7_CCP_CTRL    REG32(TIMER_PWM_BASE + 0x00E4u)
#define PWM7_PRELOAD     REG32(TIMER_PWM_BASE + 0x00E8u)
#define PWM7_COMPARE     REG32(TIMER_PWM_BASE + 0x00ECu)

/* UART1 (115200 8N1 pre-configured by BootHeader/Bootloader) */
#define UART1_DATA       REG32(UART1_BASE + 0x0000u)
#define UART1_CTRL       REG32(UART1_BASE + 0x0008u)
#define UART1_BAUD       REG32(UART1_BASE + 0x000Cu)
#define UART1_STATUS     REG32(UART1_BASE + 0x0010u)

/* SPI0 Master Controller (U2 PUYA P25D16SH 2 MiB NOR Flash) */
#define SPI0_CTRL        REG32(SPI0_BASE + 0x0000u)
#define SPI0_TX_STAT     REG32(SPI0_BASE + 0x0004u)
#define SPI0_TX_DATA     REG32(SPI0_BASE + 0x0008u)
#define SPI0_RX_STAT     REG32(SPI0_BASE + 0x000Cu)
#define SPI0_RX_DATA     REG32(SPI0_BASE + 0x0010u)
#define SPI0_MISC        REG32(SPI0_BASE + 0x0014u)

/* SysCtrl Clock Gating & Watchdog Software Reset */
#define R_SYS_CLK_EN0    REG32(SYSCTRL_BASE + 0x0010u)
#define R_SYS_CLK_EN1    REG32(SYSCTRL_BASE + 0x0014u)
#define R_WDT_CTRL       REG32(SYSCTRL_BASE + 0x0028u)
#define R_VIC_RESET_PREP REG32(VIC_BASE + 0x0038u)

/* Flash Partition Constants */
/* AppPart1 slot 0x0B2000..0x1B1FFF (1 MiB):
 *   0x0B2000..0x131FFF  firmware image (SELF_OTA limit 512 KiB)
 *   0x132000..0x1AFFFF  reserved for the scene/asset store
 *   0x1B0000..0x1B0FFF  persistent settings log
 *   0x1B1000..0x1B1FFF  reserved
 */
#define FLASH_APP1_ADDR        0x0B2000u
#define FLASH_APP1_IMAGE_MAX   0x080000u
#define FLASH_SCENE_ADDR       0x132000u
#define FLASH_SETTINGS_ADDR    0x1B0000u
#define FLASH_UPDATE_FLAG_ADDR 0x1BF000u
#define FLASH_STATE_ADDR       0x1C0000u

static inline void sysctrl_clk_enable(uint32_t module_id, uint32_t enable) {
    volatile uint32_t *reg = (module_id < 0x20u)
        ? (volatile uint32_t *)(uintptr_t)(SYSCTRL_BASE + 0x0010u + (module_id >> 4) * 4u)
        : (volatile uint32_t *)(uintptr_t)(SYSCTRL_BASE + 0x00C8u + (module_id >> 4) * 4u);
    uint32_t bit = 1u << (module_id & 0xFu);
    uint32_t v = *reg;
    if (enable) {
        v |= bit;
    } else {
        v &= ~bit;
    }
    *reg = v & 0xFFFFu;
}

static inline void gpio_set_dir(uint32_t pin, uint32_t is_out) {
    uint32_t port = pin >> 4;
    uint32_t mask = 1u << (pin & 0xFu);
    if (is_out) {
        GPIO_ATTRIB(port) |= mask;
        GPIO_DIR(port) |= mask;
    } else {
        GPIO_ATTRIB(port) &= ~mask;
        GPIO_DIR(port) &= ~mask;
    }
}

static inline void gpio_set_attrib(uint32_t pin, uint32_t high) {
    uint32_t port = pin >> 4;
    uint32_t mask = 1u << (pin & 0xFu);
    if (high) {
        GPIO_ATTRIB(port) |= mask;
    } else {
        GPIO_ATTRIB(port) &= ~mask;
    }
}

static inline void gpio_write(uint32_t pin, uint32_t val) {
    uint32_t port = pin >> 4;
    uint32_t mask = 1u << (pin & 0xFu);
    if (val) {
        GPIO_DATA(port) |= mask;
    } else {
        GPIO_DATA(port) &= ~mask;
    }
}

#ifdef TDOF_HOST_TEST
/* Host unit tests (tools/fwtest) provide these. */
__attribute__((noreturn)) void soc_watchdog_reboot(void);
uint32_t arm_control(void);
void arm_drain_writes(void);
#else
static inline void soc_watchdog_reboot(void) {
    R_VIC_RESET_PREP = 1u;
    R_WDT_CTRL = 0x8007u;
    for (;;) {
        __asm__ volatile("nop");
    }
}

static inline uint32_t arm_control(void) {
    uint32_t value;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(value));
    return value;
}

static inline void arm_drain_writes(void) {
    uint32_t zero = 0u;
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 4" : : "r"(zero) : "memory");
}
#endif /* TDOF_HOST_TEST */

#endif /* GP328XXA_REGS_H */
