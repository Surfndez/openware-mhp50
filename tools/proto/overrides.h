/*
 * Forced into every translation unit of the prototype (-include): the two places where the firmware reads the chip's
 * flash by its address are pointed at buffers instead. Without this the page would have to own every byte of memory
 * up to 0x08052F00 - 134 MB asked of the browser in one piece, which Safari and a phone refuse.
 */

#ifndef PROTO_OVERRIDES_H
#define PROTO_OVERRIDES_H

#include <stdint.h>

extern uint8_t proto_id_block[64];          /* lcd.c: the panel's factory block */
extern uint8_t proto_settings_page[256];    /* settings.c: the page the settings live in */

#define ID_BLOCK_ADDR       ((uint32_t)(uintptr_t)proto_id_block)
#define PAGE_ADDR           ((uint32_t)(uintptr_t)proto_settings_page)

#endif
