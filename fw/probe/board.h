#ifndef BOARD_H
#define BOARD_H

#include <stdint.h>

#include "ch32f20x.h"

/* GPIO CFGLR/CFGHR nibble, MODE[1:0] in the low two bits and CNF[1:0] above them. */
#define GPIO_IN_FLOAT       0x4u
#define GPIO_OUT_PP         0x3u            /* push-pull, 50 MHz */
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

/* Reload the independent watchdog, which the bootloader may have started. */
static inline void iwdg_kick(void)
{
    IWDG->CTLR = 0xAAAAu;
}

void delay_us(uint32_t us);
void delay_ms(uint32_t ms);

/* One 150 ms beep of the buzzer on PB8, driven as a GPIO at 2 kHz. */
void beep(void);

#endif
