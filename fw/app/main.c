/*
 * Application skeleton for the Miniware MHP50. The loader (fw/loader/) starts it at 0x08012000. It beeps once,
 * keeps a text log in the noinit RAM ring (a start line and one line every 5 s) and answers the vendor requests
 * of mhp50.h over USB: info, memory reads, reads of the external W25Q64, reset, clearing the fault record.
 * Whatever faults ends in fault.c, which resets into the loader.
 */

#include "board.h"
#include "log.h"
#include "mhp50.h"
#include "usb.h"
#include "spi.h"

#define LOG_PERIOD_MS       5000u

static volatile uint32_t ticks_ms;

void SysTick_Handler(void)
{
    ticks_ms++;
}

static bool app_in_request(const struct usb_setup *s, uint8_t *reply, uint16_t *len)
{
    uint32_t address = usb_setup_addr(s);

    if (s->bRequest != REQ_SPI_READ || address >= W25Q64_SIZE || s->wLength > W25Q64_SIZE - address) {
        return false;
    }
    w25q_read(address, reply, s->wLength);
    *len = s->wLength;
    return true;
}

static const struct usb_config usb_config = {
    .mode = MODE_APP,
    .in_request = app_in_request,
};

int main(void)
{
    uint32_t next_log_ms = LOG_PERIOD_MS;

    iwdg_kick();
    systick_start(true);
    __enable_irq();
    log_init();
    log_printf("start: build %lu\n", (unsigned long)vectors[VECTOR_ID_WORD]);
    beep();
    spi1_init();
    iwdg_kick();
    usb_init(&usb_config);
    for (;;) {
        iwdg_kick();
        usb_poll();
        if ((int32_t)(ticks_ms - next_log_ms) >= 0) {
            log_printf("alive: %lu s\n", ticks_ms / 1000u);
            next_log_ms += LOG_PERIOD_MS;
        }
    }
}
