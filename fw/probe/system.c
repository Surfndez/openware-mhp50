/* The clock tree as the stock application sets it up (SystemInit 0x08025834 and SetSysClockTo96_HSE 0x08024BEC):
 * HSE through the PLL to 96 MHz, AHB and both APB buses undivided. The vector table is not set here. */

#include "ch32f20x.h"

#define HSE_STARTUP_TIMEOUT_LOOPS   0x1000u

static void set_sysclk_96_hse(void)
{
    volatile uint32_t counter = 0;      /* volatile like the stock and WCH loops, so the timeout is as long */

    RCC->CTLR |= RCC_HSEON;
    while (!(RCC->CTLR & RCC_HSERDY) && ++counter != HSE_STARTUP_TIMEOUT_LOOPS) {
    }
    if (!(RCC->CTLR & RCC_HSERDY)) {
        return;
    }
    RCC->CFGR0 &= ~(RCC_PLLSRC | RCC_PLLXTPRE | RCC_PLLMULL);
    RCC->CFGR0 |= RCC_PLLSRC_HSE | RCC_PLLXTPRE_HSE | RCC_PLLMULL12;
    RCC->CTLR |= RCC_PLLON;
    while (!(RCC->CTLR & RCC_PLLRDY)) {
    }
    RCC->CFGR0 = (RCC->CFGR0 & ~RCC_SW) | RCC_SW_PLL;
    while ((RCC->CFGR0 & RCC_SWS) != 0x08u) {
    }
}

void SystemInit(void)
{
    RCC->CTLR |= 0x00000001u;
    RCC->CFGR0 &= 0xF0FF0000u;
    RCC->CTLR &= 0xFEF6FFFFu;
    RCC->CTLR &= 0xFFFBFFFFu;
    RCC->CFGR0 &= 0xFF80FFFFu;
    RCC->INTR = 0x009F0000u;
    set_sysclk_96_hse();
}
