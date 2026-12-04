#include "uart.h"
#include "gp328xxa_regs.h"

void uart1_init(void) {
    /* BootHeader/Bootloader already configured UART1 (IOB[4:5], 115200 8N1). */
    sysctrl_clk_enable(0x38u, 1u);
    sysctrl_clk_enable(0x39u, 1u);
}

void uart1_putc(char c) {
    uint32_t guard = 200000u;
    while ((UART1_STATUS & 0x20u) && --guard) {
        __asm__ volatile("nop");
    }
    UART1_DATA = (uint32_t)(uint8_t)c;
}

void uart1_puts(const char *s) {
    while (*s) {
        if (*s == '\n') {
            uart1_putc('\r');
        }
        uart1_putc(*s++);
    }
}

void uart1_put_hex8(uint8_t v) {
    static const char hex[] = "0123456789ABCDEF";
    uart1_putc(hex[(v >> 4) & 0xFu]);
    uart1_putc(hex[v & 0xFu]);
}

void uart1_put_hex32(uint32_t v) {
    uart1_put_hex8((uint8_t)(v >> 24));
    uart1_put_hex8((uint8_t)(v >> 16));
    uart1_put_hex8((uint8_t)(v >> 8));
    uart1_put_hex8((uint8_t)(v & 0xFFu));
}

void uart1_put_u32(uint32_t v) {
    char buf[12];
    int n = 0;
    if (v == 0u) {
        uart1_putc('0');
        return;
    }
    while (v > 0u && n < (int)sizeof(buf)) {
        buf[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0) {
        uart1_putc(buf[--n]);
    }
}
