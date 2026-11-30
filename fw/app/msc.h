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

/*
 * The firmware has written the volume (disk.c): the host's cached FAT and root directory are stale. The next command
 * that is not REQUEST SENSE fails with UNIT ATTENTION (sense 06h, ASC 28h 00h), which is a removable medium telling
 * the host to read the volume afresh. Safe from the main loop while the protocol runs in the interrupt.
 */
void msc_medium_changed(void);

/* Whether the host may write the volume at all. A run owns it: WRITE(10) is then refused as WRITE PROTECTED
 * (sense 07h, ASC 27h 00h), because the run writes its log into clusters the host does not know are taken. */
void msc_allow_writes(bool allow);

#endif
