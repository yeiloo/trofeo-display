#ifndef TROFEO_UART_H
#define TROFEO_UART_H

#include <stdint.h>

void uart1_init(void);
void uart1_putc(char c);
void uart1_puts(const char *s);
void uart1_put_hex8(uint8_t v);
void uart1_put_hex32(uint32_t v);
void uart1_put_u32(uint32_t v);

#endif /* TROFEO_UART_H */
