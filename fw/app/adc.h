#ifndef ADC_H
#define ADC_H

#include <stdint.h>

/* ADC1 channels of the board (docs/mhp50.md 2) */
#define ADC_CH_PA2          2u              /* VIN of USB-C */
#define ADC_CH_PA3          3u              /* module NTC; adapter id */
#define ADC_CH_PB0          8u              /* heater resistance amplifier */
#define ADC_CH_PC3          13u             /* VIN of the DC jack */
#define ADC_CH_PC5          15u             /* plate thermocouple amplifier */
#define ADC_CH_TEMP         16u             /* MCU temperature sensor */

/* ADC1 reset and set up as the stock application does, PA2, PA3, PC3, PC5 and PB0 analog inputs, calibrated. */
void adc_init(void);

/* The offset the WCH calibration found, added to every conversion. */
int16_t adc_offset(void);

/* One conversion of the channel with the offset added, 0..4095. */
uint16_t adc_read(unsigned channel);

/* The mean of five conversions, as the stock reads its temperatures. */
uint16_t adc_read_avg5(unsigned channel);

/* The MCU temperature, deg C, as the stock's mcu_temp_read 0x0801C5C0. */
int32_t adc_mcu_temp_c(void);

#endif
