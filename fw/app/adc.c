/*
 * ADC1 as the stock application uses it (adc_init_pa3_pc5_pb0 0x0801B548, adc_read 0x0801B5F4; docs/mhp50.md 6): one
 * regular conversion at a time, started by software, 239.5 cycles of sampling with the ADC clock at PCLK2 / 8 = 12 MHz,
 * the offset of the WCH calibration added and the sum held to 0..4095. The bootloader leaves ADC1 running: it is reset
 * first.
 */

#include "adc.h"
#include "board.h"

#define SAMPLE_239_5        7u              /* SMPx code of 239.5 cycles */
#define CAL_ROUNDS          10u
#define CAL_KEPT            6u              /* the middle ones of the sorted rounds */
#define AVERAGE             5u

/* Factory calibration of the temperature sensor: the high half deg C, the low half mV at that temperature. */
#define TS_CAL              (*(const volatile uint32_t *)0x1FFFF720u)

static int16_t offset;

static void calibrate_once(void)
{
    ADC1->CTLR2 |= ADC_RSTCAL;
    while (ADC1->CTLR2 & ADC_RSTCAL) {
    }
    ADC1->CTLR2 |= ADC_CAL;
    while (ADC1->CTLR2 & ADC_CAL) {
    }
}

/*
 * ADC_GetCalibrationOffset 0x0801B000, the WCH EVT's Get_CalibrationValue: ten calibrations, each result read from
 * RDATAR, sorted; the offset is 2048 less the rounded mean of the middle six.
 */
static int16_t calibration_offset(void)
{
    uint16_t v[CAL_ROUNDS];
    uint16_t sum = 0;

    for (unsigned i = 0; i < CAL_ROUNDS; i++) {
        calibrate_once();
        v[i] = (uint16_t)ADC1->RDATAR;
    }
    for (unsigned i = 0; i < CAL_ROUNDS; i++) {
        for (unsigned j = 0; j + 1u < CAL_ROUNDS; j++) {
            if (v[j] > v[j + 1u]) {
                uint16_t t = v[j];

                v[j] = v[j + 1u];
                v[j + 1u] = t;
            }
        }
    }
    for (unsigned i = 0; i < CAL_KEPT; i++) {
        sum += v[i + (CAL_ROUNDS - CAL_KEPT) / 2u];
    }
    return (int16_t)(2048 - (int16_t)(sum / CAL_KEPT + (sum % CAL_KEPT) / 3u));
}

void adc_init(void)
{
    RCC->APB2PCENR |= RCC_IOPAEN | RCC_IOPBEN | RCC_IOPCEN | RCC_ADC1EN;
    RCC->APB2PRSTR |= RCC_ADC1RST;
    RCC->APB2PRSTR &= ~RCC_ADC1RST;
    RCC->CFGR0 = (RCC->CFGR0 & ~RCC_ADCPRE) | RCC_ADCPRE_DIV8;

    gpio_cfg(GPIOA, 2, GPIO_ANALOG);
    gpio_cfg(GPIOA, 3, GPIO_ANALOG);
    gpio_cfg(GPIOC, 3, GPIO_ANALOG);
    gpio_cfg(GPIOC, 5, GPIO_ANALOG);
    gpio_cfg(GPIOB, 0, GPIO_ANALOG);

    /* ADC_Init: independent, one channel, single conversion, right aligned, started by SWSTART (EXTSEL 111). */
    ADC1->CTLR2 = ADC_EXTSEL;
    ADC1->CTLR2 |= ADC_ADON;
    calibrate_once();
    offset = calibration_offset();
    ADC1->CTLR2 |= ADC_TSVREFE;
}

int16_t adc_offset(void)
{
    return offset;
}

uint16_t adc_read(unsigned channel)
{
    int32_t value;

    if (channel < 10u) {
        ADC1->SAMPTR2 = (ADC1->SAMPTR2 & ~(7u << (3u * channel))) | (SAMPLE_239_5 << (3u * channel));
    } else {
        ADC1->SAMPTR1 = (ADC1->SAMPTR1 & ~(7u << (3u * (channel - 10u)))) | (SAMPLE_239_5 << (3u * (channel - 10u)));
    }
    ADC1->RSQR3 = channel;                  /* the only rank of the regular sequence */
    ADC1->CTLR2 |= ADC_EXTTRIG | ADC_SWSTART;
    while (!(ADC1->STATR & ADC_EOC)) {
    }
    ADC1->STATR = ~(uint32_t)ADC_EOC;
    value = (int32_t)(uint16_t)ADC1->RDATAR + offset;
    return value < 0 ? 0u : value > 4095 ? 4095u : (uint16_t)value;
}

uint16_t adc_read_avg5(unsigned channel)
{
    uint32_t sum = 0;

    for (unsigned i = 0; i < AVERAGE; i++) {
        sum += adc_read(channel);
    }
    return (uint16_t)(sum / AVERAGE);
}

/*
 * Five conversions to mV at 3.3 V full scale, then 4.3 mV a degree down from the factory point (mcu_temp_from_mV
 * 0x080261E8).
 */
int32_t adc_mcu_temp_c(void)
{
    uint32_t sum = 0;
    uint32_t cal = TS_CAL;

    for (unsigned i = 0; i < AVERAGE; i++) {
        sum += adc_read(ADC_CH_TEMP);
    }

    int32_t mv = (int32_t)(sum * 3300u / (AVERAGE * 4096u));

    return (int32_t)(cal >> 16) - ((mv - (int32_t)(cal & 0xFFFFu)) * 10 + 21) / 43;
}
