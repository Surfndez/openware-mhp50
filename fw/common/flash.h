/* Programming of the CH32F208 internal flash (WCH EVT ch32f20x_flash.c), linked into the loader and the application
 * (settings.c, FLASh:ERASe and FLASh:WRITe of scpi.h). */

#ifndef FLASH_H
#define FLASH_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Both refuse anything outside [LOADER_BASE, APP_END): the Miniware bootloader below and the calibration block above
 * are never touched. Which part of that an image may change is the caller's to check (scpi_core.c, settings.c).
 */

/* Erase the 256-byte page at addr (256-aligned) and check that it reads erased (0xE339E339 on this chip). */
bool flash_erase_page(uint32_t addr);

/* Program len bytes (even, nonzero) at the even addr into erased flash, then compare them back. */
bool flash_write(uint32_t addr, const uint8_t *data, uint16_t len);

#endif
