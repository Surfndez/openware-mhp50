#include "board.h"

#define SYSCLK_HZ           96000000u
#define BEEP_HZ             2000u
#define BEEP_MS             150u
#define BUZZER_PIN          8

void gpio_cfg(GPIO_TypeDef *port, unsigned pin, uint32_t mode)
{
    volatile uint32_t *reg = pin < 8 ? &port->CFGLR : &port->CFGHR;
    unsigned shift = (pin & 7u) * 4u;

    *reg = (*reg & ~(0xFu << shift)) | (mode << shift);
}

/* SysTick polled on HCLK, no interrupt; us is at most 174762 (the 24-bit reload). */
void delay_us(uint32_t us)
{
    SysTick->CTRL = 0;
    SysTick->LOAD = us * (SYSCLK_HZ / 1000000u) - 1u;
    SysTick->VAL = 0;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_ENABLE_Msk;
    while (!(SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk)) {
    }
    SysTick->CTRL = 0;
}

void delay_ms(uint32_t ms)
{
    while (ms--) {
        delay_us(1000);
    }
}

void beep(void)
{
    const uint32_t half_period_us = 1000000u / BEEP_HZ / 2u;

    RCC->APB2PCENR |= RCC_IOPBEN;
    gpio_clear(GPIOB, BUZZER_PIN);
    gpio_cfg(GPIOB, BUZZER_PIN, GPIO_OUT_PP);
    for (uint32_t i = 0; i < BEEP_MS * BEEP_HZ / 1000u * 2u; i++) {
        if (i & 1u) {
            gpio_clear(GPIOB, BUZZER_PIN);
        } else {
            gpio_set(GPIOB, BUZZER_PIN);
        }
        delay_us(half_period_us);
    }
    gpio_clear(GPIOB, BUZZER_PIN);
}
