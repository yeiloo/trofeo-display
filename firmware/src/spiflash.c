#include "spiflash.h"
#include "gp328xxa_regs.h"
#include "pwm_bl.h"

static int spi0_tx_byte(uint8_t b, uint8_t *rx_out) {
    SPI0_TX_DATA = b;
    uint32_t guard = 200000u;
    while ((SPI0_RX_STAT & 0x07u) == 0u) {
        if (--guard == 0u) {
            return -1;
        }
    }
    uint8_t in = (uint8_t)SPI0_RX_DATA;
    if (rx_out) {
        *rx_out = in;
    }
    return 0;
}

static void spi0_begin_cs(void) {
    gpio_write(PIN_IOD0_SPI0_CS, 0u);
    SPI0_CTRL |= 0x0800u; /* Reset FIFOs */
    SPI0_TX_STAT = 0u;
    SPI0_RX_STAT = 0u;
    SPI0_CTRL = (SPI0_CTRL & ~0x0030u) | 0x8000u; /* Mode 0 */
}

static void spi0_end_cs(void) {
    gpio_write(PIN_IOD0_SPI0_CS, 1u);
}

static int spi0_transfer(const uint8_t *tx, uint32_t tx_len, uint8_t *rx, uint32_t rx_len) {
    spi0_begin_cs();
    for (uint32_t i = 0; i < tx_len; ++i) {
        if (spi0_tx_byte(tx[i], (uint8_t *)0) != 0) {
            spi0_end_cs();
            return -1;
        }
    }
    for (uint32_t i = 0; i < rx_len; ++i) {
        if (spi0_tx_byte(0x00u, &rx[i]) != 0) {
            spi0_end_cs();
            return -2;
        }
    }
    spi0_end_cs();
    return 0;
}

static int spi0_transfer_tx2(
    const uint8_t *tx1, uint32_t tx1_len,
    const uint8_t *tx2, uint32_t tx2_len
) {
    spi0_begin_cs();
    for (uint32_t i = 0; i < tx1_len; ++i) {
        if (spi0_tx_byte(tx1[i], (uint8_t *)0) != 0) {
            spi0_end_cs();
            return -1;
        }
    }
    for (uint32_t i = 0; i < tx2_len; ++i) {
        if (spi0_tx_byte(tx2[i], (uint8_t *)0) != 0) {
            spi0_end_cs();
            return -2;
        }
    }
    spi0_end_cs();
    return 0;
}

static int flash_wait_ready(uint32_t timeout_ms) {
    uint8_t cmd = 0x05u; /* RDSR */
    uint8_t sr = 0xFFu;
    for (uint32_t i = 0; i < timeout_ms; ++i) {
        if (spi0_transfer(&cmd, 1u, &sr, 1u) == 0 && (sr & 0x01u) == 0u) {
            return 0;
        }
        delay_ms(1u);
    }
    return -1;
}

void spiflash_init(void) {
    /* 1. Enable SPI0 module clock (module 0x15) */
    sysctrl_clk_enable(0x15u, 1u);

    /* 2. Configure IOD[0:5] for SPI0 with manual GPIO CS on IOD[0] */
    GPIO_DRV(3) |= 0x3Fu;
    R_FUNPOS0 |= 0x40000000u;
    R_FUNPOS0 |= 0x00004000u;
    GPIO_ATTRIB(3) |= 0x39u;
    GPIO_DIR(3) = (GPIO_DIR(3) & ~0x38u) | 0x01u;
    GPIO_DATA(3) = (GPIO_DATA(3) & ~0x38u) | 0x01u;

    gpio_set_dir(PIN_IOD0_SPI0_CS, 1u);
    gpio_set_attrib(PIN_IOD0_SPI0_CS, 1u);
    gpio_write(PIN_IOD0_SPI0_CS, 1u);

    /* 3. Route SPI0 pads to SPI0 master controller */
    R_FUNPOS2 |= 0x00000008u;

    /* 4. Soft-reset SPI0 controller and FIFOs */
    SPI0_CTRL &= 0x000000C0u;
    SPI0_TX_STAT = 0u;
    SPI0_RX_STAT = 0u;
    SPI0_MISC = 0u;
    SPI0_CTRL |= 0x0800u;
    SPI0_TX_STAT |= 0x8000u;
    SPI0_RX_STAT |= 0x8000u;

    /* 5. Re-enable SPI0 master: Mode 0, slow clock div=5 (171M/64 = 2.67 MHz) */
    SPI0_TX_STAT = 0u;
    SPI0_RX_STAT = 0u;
    SPI0_MISC = 0u;
    SPI0_CTRL = 0x8005u;
}

int spiflash_read_jedec(uint8_t out_jedec[3]) {
    uint8_t cmd = 0x9Fu;
    return spi0_transfer(&cmd, 1u, out_jedec, 3u);
}

int spiflash_read(uint32_t addr, uint8_t *buf, uint32_t len) {
    uint8_t cmd[4] = {
        0x03u,
        (uint8_t)((addr >> 16) & 0xFFu),
        (uint8_t)((addr >> 8) & 0xFFu),
        (uint8_t)(addr & 0xFFu),
    };
    return spi0_transfer(cmd, 4u, buf, len);
}

int spiflash_erase_4k(uint32_t addr) {
    /* Safety fence: NEVER allow erasing Bootloader (0x000000..0x00FFFF),
     * stock App0 (0x010000..0x0B1FFF), or factory params (0x1FD000..0x1FFFFF).
     */
    if (addr < FLASH_APP1_ADDR || addr >= 0x1FD000u) {
        return -10;
    }

    (void)flash_wait_ready(100u);

    uint8_t wren = 0x06u;
    if (spi0_transfer(&wren, 1u, (uint8_t *)0, 0u) != 0) {
        return -2;
    }
    uint8_t cmd[4] = {
        0x20u,
        (uint8_t)((addr >> 16) & 0xFFu),
        (uint8_t)((addr >> 8) & 0xFFu),
        (uint8_t)(addr & 0xFFu),
    };
    if (spi0_transfer(cmd, 4u, (uint8_t *)0, 0u) != 0) {
        return -3;
    }
    if (flash_wait_ready(500u) != 0) {
        delay_ms(350u);
    }
    return 0;
}

int spiflash_program(uint32_t addr, const uint8_t *data, uint32_t len) {
    if (addr < FLASH_APP1_ADDR || (addr + len) > 0x1FD000u) {
        return -10;
    }
    while (len > 0u) {
        uint32_t page_rem = 256u - (addr & 0xFFu);
        uint32_t chunk = (len < page_rem) ? len : page_rem;

        if (flash_wait_ready(200u) != 0) {
            return -1;
        }
        uint8_t wren = 0x06u;
        if (spi0_transfer(&wren, 1u, (uint8_t *)0, 0u) != 0) {
            return -2;
        }
        uint8_t cmd[4] = {
            0x02u,
            (uint8_t)((addr >> 16) & 0xFFu),
            (uint8_t)((addr >> 8) & 0xFFu),
            (uint8_t)(addr & 0xFFu),
        };
        if (spi0_transfer_tx2(cmd, 4u, data, chunk) != 0) {
            return -3;
        }
        if (flash_wait_ready(200u) != 0) {
            return -4;
        }
        addr += chunk;
        data += chunk;
        len -= chunk;
    }
    return 0;
}
