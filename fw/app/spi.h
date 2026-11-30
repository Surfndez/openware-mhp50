#ifndef SPI_H
#define SPI_H

#include <stdint.h>

#define SPI1_DISPLAY_CS     4               /* PA4: high except during a display transfer in lcd.c */

/* SPI1 as the stock application sets it up (spi1_init 0x0801CA84): master, mode 3, PCLK2/4, MSB first, software NSS. */
void spi1_init(void);

/* One byte out and one in; returns when the byte is through, so the caller may raise a chip select right after. */
uint8_t spi1_xfer(uint8_t out);

/* W25Q64 read command 0x03 at a 24-bit address into dst. */
void w25q_read(uint32_t address, uint8_t *dst, uint16_t len);

#endif
