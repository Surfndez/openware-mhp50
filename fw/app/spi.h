#ifndef SPI_H
#define SPI_H

#include <stdbool.h>
#include <stdint.h>

#define SPI1_DISPLAY_CS     4               /* PA4: high except during a display transfer in lcd.c */

/* SPI1 as the stock application sets it up (spi1_init 0x0801CA84): master, mode 3, PCLK2/4, MSB first, software NSS. */
void spi1_init(void);

/* One byte out and one in; returns when the byte is through, so the caller may raise a chip select right after. */
uint8_t spi1_xfer(uint8_t out);

#define W25Q_SIZE           0x800000u       /* the whole W25Q64, 8 MiB */

/*
 * The USB disk: the stock application's FAT volume MHP50_APP, 512 blocks of 4 KB from 0x400000 (docs/mhp50.md 1.9).
 * Only these addresses are ever erased or programmed: below them is the Miniware bootloader's DFU disk
 * (0x200000-0x3FFFFF), above them nothing that is ours.
 */
#define W25Q_DISK_BASE      0x400000u
#define W25Q_DISK_BLOCKS    512u
#define W25Q_BLOCK_SIZE     4096u           /* one erase sector */
#define W25Q_PAGE_SIZE      256u            /* one page program */
#define W25Q_DISK_END       (W25Q_DISK_BASE + W25Q_DISK_BLOCKS * W25Q_BLOCK_SIZE)

/*
 * The W25Q64 calls below and the display (lcd.c) share SPI1 without a lock: every call raises its chip select before
 * it returns and none of them calls board_idle() while its chip select is low, so a transfer of one never starts
 * inside a transfer of the other.
 * The USB interrupt does not use them: msc_work() and the main loop do, outside it.
 */

/* W25Q64 read command 0x03 at a 24-bit address into dst. */
void w25q_read(uint32_t address, uint8_t *dst, uint16_t len);

/* Write the 4 KB block at address, a multiple of 4 KB: sector erase 0x20, then 16 page programs 0x02, each after
 * write enable 0x06 and followed by the busy wait on status 0x05. False, with nothing done, when the block is not
 * inside the disk: the erase and the program refuse every address outside [W25Q_DISK_BASE, W25Q_DISK_END). */
bool w25q_write_block(uint32_t address, const uint8_t *data);

/*
 * The two halves of the block write, for a writer that owns its own flash and pays for the erase only when it
 * crosses into a new sector (runlog.c). Each refuses, with nothing done, an address outside the disk and returns
 * when the chip is idle again: the erase takes 45 ms typical and up to 400 ms, a page program 0.4 to 3 ms.
 */
bool w25q_erase_block(uint32_t address);                            /* the 4 KB sector that holds address */
bool w25q_program_page(uint32_t address, const uint8_t *data);      /* 256 bytes at address, a multiple of 256 */

#endif
