#ifndef BOARD_H
#define BOARD_H

#include <stdbool.h>
#include <stdint.h>

#include "ch32f20x.h"

/* GPIO CFGLR/CFGHR nibble, MODE[1:0] in the low two bits and CNF[1:0] above them. */
#define GPIO_ANALOG         0x0u
#define GPIO_IN_FLOAT       0x4u
#define GPIO_IN_PULL        0x8u            /* input with a pull resistor, the ODR bit picks the direction */
#define GPIO_OUT_PP         0x3u            /* push-pull, 50 MHz */
#define GPIO_OUT_OD         0x7u            /* open drain, 50 MHz */
#define GPIO_AF_PP          0xBu            /* alternate function push-pull, 50 MHz */

void gpio_cfg(GPIO_TypeDef *port, unsigned pin, uint32_t mode);

static inline void gpio_set(GPIO_TypeDef *port, unsigned pin)
{
    port->BSHR = 1u << pin;
}

static inline void gpio_clear(GPIO_TypeDef *port, unsigned pin)
{
    port->BCR = 1u << pin;
}

/* Reload the independent watchdog, which the bootloader started and nothing can stop. */
static inline void iwdg_kick(void)
{
    IWDG->CTLR = 0xAAAAu;
}

/* Run SysTick as a 1 ms down counter; with interrupt its handler (SysTick_Handler) runs every millisecond. */
void systick_start(bool interrupt);

/* Busy waits that only read SysTick, so they work with its interrupt on or off; systick_start first. */
void delay_us(uint32_t us);
void delay_ms(uint32_t ms);

/* Drivers call it while they wait, between transfers that may be split; an image that links such a driver defines it
 * (the application: fw/app/main.c, where it runs the USB work that needs SPI1: a deferred W25Q64 read and a disk
 * block read or write; a block write erases and programs 4 KB, tens of ms and up to about 0.45 s). */
void board_idle(void);

/* Milliseconds since the image started, for what times itself (the application: fw/app/main.c, from SysTick; an
 * image whose code asks for them defines it). */
uint32_t board_ms(void);

/* One 150 ms beep of the buzzer on PB8, driven as a GPIO at 2 kHz. */
void beep(void);

/* Reset the chip; with stay_in_loader the next start stays in the loader (noinit.boot_magic). */
void board_reset(bool stay_in_loader) __attribute__((noreturn));

#endif
