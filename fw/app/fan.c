/*
 * The fan: TIM5 channel 2 PWM on PA1 and the tach on PA0 through TIM2 (fan_tim5_pwm_init 0x080157C4,
 * fan_tach_tim2_init 0x08015760, fan_set_percent 0x0801BBE0, fan_rpm_measure 0x0801BC88, fan_by_temp 0x0801BCC0;
 * docs/mhp50.md 2, 10.1). The timers run from the 96 MHz APB1 clock.
 */

#include "fan.h"
#include "board.h"

#define PIN_TACH            0               /* PA0 */
#define PIN_PWM             1               /* PA1 */

#define RCC_TIM5EN          0x00000008u     /* APB1 clock of TIM5; ch32f20x.h has no name for it */

/* 96 MHz / (PSC + 1) / (ARR + 1) = 32 kHz; the compare value is the percent times PWM_PER_PCT. */
#define PWM_PSC             2u
#define PWM_ARR             999u
#define PWM_PER_PCT         ((PWM_ARR + 1u) / 100u)

#define RPM_SCALE           30000u          /* rpm = pulses * RPM_SCALE / ms: 60 s / 2 pulses a revolution, in ms */

static uint32_t tach_ms;

void fan_init(uint32_t now_ms)
{
    RCC->APB1PCENR |= RCC_TIM2EN | RCC_TIM5EN;
    RCC->APB2PCENR |= RCC_IOPAEN;
    /* The bootloader uses TIM2 for delays and may leave it counting. */
    RCC->APB1PRSTR |= RCC_TIM2RST;
    RCC->APB1PRSTR &= ~RCC_TIM2RST;

    /* PWM mode 1 with the compare value preloaded, so a new duty takes effect at the start of a period. Counting up,
     * 0 is a line held low; the stock counts down, which leaves a one-tick pulse in every period at 0. */
    TIM5->PSC = PWM_PSC;
    TIM5->ATRLR = PWM_ARR;
    TIM5->CH2CVR = 0;
    TIM5->CHCTLR1 = TIM_OC2M_2 | TIM_OC2M_1 | TIM_OC2PE;
    TIM5->CCER = TIM_CC2E;
    TIM5->SWEVGR = TIM_UG;
    TIM5->CTLR1 = TIM_ARPE | TIM_CEN;
    gpio_cfg(GPIOA, PIN_PWM, GPIO_AF_PP);

    /* The tach pulses on ETR (PA0, pulled up) are the counter's clock: no prescaler, no filter, rising edge. */
    gpio_cfg(GPIOA, PIN_TACH, GPIO_IN_PULL);
    gpio_set(GPIOA, PIN_TACH);
    TIM2->PSC = 0;
    TIM2->ATRLR = 0xFFFFu;
    TIM2->SMCFGR = TIM_ECE;
    TIM2->CNT = 0;
    TIM2->CTLR1 = TIM_CEN;
    tach_ms = now_ms;
}

void fan_set(uint8_t pct)
{
    if (pct > 100u) {
        pct = 100u;
    }
    TIM5->CH2CVR = (uint16_t)(pct * PWM_PER_PCT);
}

uint32_t fan_rpm(uint32_t now_ms)
{
    uint32_t pulses = TIM2->CNT;
    uint32_t interval_ms = now_ms - tach_ms;

    TIM2->CNT = 0;
    tach_ms = now_ms;
    return pulses * RPM_SCALE / interval_ms;
}

uint8_t fan_auto_pct(int32_t ntc_dc)
{
    int32_t t = ntc_dc / 10;

    if (t < 50) {
        return 0;
    }
    if (t > 70) {
        return 95;
    }
    return (uint8_t)((t - 50) * 65 / 20 + 30);
}
