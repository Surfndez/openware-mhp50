#include "board.h"
#include "mhp50.h"

#define SYSCLK_HZ           96000000u
#define BEEP_HZ             2000u
#define BEEP_MS             150u
#define BUZZER_PIN          8

__attribute__((section(".noinit")))
volatile struct noinit noinit;

void gpio_cfg(GPIO_TypeDef *port, unsigned pin, uint32_t mode)
{
    volatile uint32_t *reg = pin < 8 ? &port->CFGLR : &port->CFGHR;
    unsigned shift = (pin & 7u) * 4u;

    *reg = (*reg & ~(0xFu << shift)) | (mode << shift);
}

void systick_start(bool interrupt)
{
    /*
     * The Miniware bootloader leaves SysTick at the lowest priority; back to the one it has from the reset, the one
     * every other interrupt here keeps. The application's tick meters the heater's PWM bursts and counts the
     * milliseconds everything else reads, so it must preempt the longer interrupts (fw/app/pd.c takes up to about
     * 2.5 ms when it takes in a source's capabilities and asks for a profile).
     */
    NVIC_SetPriority(SysTick_IRQn, 0);
    SysTick->LOAD = SYSCLK_HZ / 1000u - 1u;
    SysTick->VAL = 0;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_ENABLE_Msk
                  | (interrupt ? SysTick_CTRL_TICKINT_Msk : 0u);
}

/* Counts the SysTick cycles elapsed between reads; a read must come at least once per period (1 ms). */
void delay_us(uint32_t us)
{
    uint32_t ticks = us * (SYSCLK_HZ / 1000000u);
    uint32_t last = SysTick->VAL;

    while (ticks != 0) {
        uint32_t now = SysTick->VAL;
        uint32_t step = last >= now ? last - now : last + SysTick->LOAD + 1u - now;

        last = now;
        ticks = step < ticks ? ticks - step : 0;
    }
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

void board_reset(bool stay_in_loader)
{
    noinit.boot_magic = stay_in_loader ? BOOT_MAGIC : 0;
    NVIC_SystemReset();
    for (;;) {
    }
}
