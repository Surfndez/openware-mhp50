/*
 * Probe image for the Miniware MHP50: the stock bootloader installs it from its DFU disk at 0x08010000. It beeps
 * once, so that the bootloader is known to have started it, and then answers the vendor requests of probe.h
 * over USB (tools/mhp50.py): memory reads and reads of the external W25Q64.
 */

#include "board.h"
#include "probe.h"
#include "spi.h"
#include "usb.h"

const uint32_t build_id = IMAGE_ID;

int main(void)
{
    iwdg_kick();
    beep();
    spi1_init();
    iwdg_kick();
    usb_init();
    for (;;) {
        iwdg_kick();
        usb_poll();
    }
}
