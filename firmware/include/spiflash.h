#ifndef TROFEO_SPIFLASH_H
#define TROFEO_SPIFLASH_H

#include <stdint.h>

void spiflash_init(void);
int spiflash_read_jedec(uint8_t out_jedec[3]);
int spiflash_read(uint32_t addr, uint8_t *buf, uint32_t len);
int spiflash_erase_4k(uint32_t addr);
int spiflash_program(uint32_t addr, const uint8_t *data, uint32_t len);

#endif /* TROFEO_SPIFLASH_H */
