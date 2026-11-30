/* The USB disk for the host: mass storage, Bulk-Only Transport, SCSI, on the W25Q64 volume of spi.h. */

#ifndef MSC_H
#define MSC_H

#include <stdbool.h>
#include <stdint.h>

#include "usb.h"

/* What goes into the application's struct usb_config. */
extern const uint8_t msc_config_descr[];
void msc_configured(void);
bool msc_class_request(const struct usb_setup *s, uint8_t *reply, uint16_t *len);
void msc_transfer_done(uint8_t ep);
void msc_halt_cleared(uint8_t ep);

/* Outside the USB interrupt (main loop, board_idle): the W25Q64 read or write the command waits for, if any. */
void msc_work(void);

/* Blocks the host has written since the start. */
uint32_t msc_blocks_written(void);

#endif
