/*
 * Permanent USB loader of the Miniware MHP50. The Miniware bootloader installs it from its DFU disk once at
 * 0x08010000 and from then on starts it after every reset. It starts the application at 0x08012000 at once, unless
 *   - the previous run asked to stay (noinit.boot_magic, set by SYSTem:RESet LOAD and by the application's fault
 *     handler), or
 *   - the watchdog reset the chip, that is, the application hung, or
 *   - there is no valid application.
 * Otherwise it is a USB serial port that answers the commands of both images in fw/app/scpi.h (read memory, erase and
 * program the application range, reset, the log and the fault record the application left), so the application can
 * be flashed and debugged from the host without any button.
 *
 * Nothing is interrupt driven: everything is polled from the main loop.
 */

#include "board.h"
#include "mhp50.h"
#include "scpi_core.h"
#include "usb.h"

/* A valid application: its stack in RAM below the noinit area, a Thumb reset vector inside its range, the magic. */
static bool app_valid(void)
{
    uint32_t sp = *(const volatile uint32_t *)APP_BASE;
    uint32_t reset = *(const volatile uint32_t *)(APP_BASE + 4u);
    uint32_t magic = *(const volatile uint32_t *)APP_MAGIC_ADDR;

    return sp > RAM_BASE && sp <= NOINIT_BASE && (sp & 3u) == 0
        && (reset & 1u) != 0 && reset >= APP_BASE && reset < APP_END
        && magic == IMAGE_MAGIC;
}

/* Interrupts are still masked from Reset_Handler; the application's startup sets the vector table. */
static void app_start(void) __attribute__((noreturn));
static void app_start(void)
{
    uint32_t sp = *(const volatile uint32_t *)APP_BASE;
    uint32_t reset = *(const volatile uint32_t *)(APP_BASE + 4u);

    iwdg_kick();
    __asm__ volatile(
        "msr    msp, %0\n"
        "bx     %1\n"
        :: "r"(sp), "r"(reset)
        : "memory");
    __builtin_unreachable();
}

/* The loader rewrites the application, nothing else; the commands it has are those of every image. */
const struct scpi_image scpi_image = {
    .mode = MODE_LOADER,
    .pipes = 1,
    .flash_base = APP_BASE,
    .flash_end = APP_END,
};

const struct usb_config usb_config = {
    .mode = MODE_LOADER,
};

int main(void)
{
    /* The Miniware bootloader leaves the reset flags alone (no access to RCC_RSTSCKR in re/boot); they go on to
     * SYSTem:INFO? of this loader and of the application it starts. */
    bool stay;

    noinit.reset_flags = RCC->RSTSCKR;
    stay = noinit.boot_magic == BOOT_MAGIC || (noinit.reset_flags & RCC_IWDGRSTF) != 0;
    iwdg_kick();
    RCC->RSTSCKR |= RCC_RMVF;
    noinit.boot_magic = 0;
    if (!stay && app_valid()) {
        app_start();
    }
    systick_start(false);
    usb_init();
    for (;;) {
        iwdg_kick();
        usb_poll();
        scpi_poll();
        usb_serial_poll();
    }
}
