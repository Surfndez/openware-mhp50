#ifndef FAN_H
#define FAN_H

#include <stdint.h>

/*
 * The fan as the stock application drives it (docs/mhp50.md 10.1): PWM on PA1 from TIM5 channel 2 at 32 kHz, and the
 * tachometer on PA0 counted by TIM2 as an external clock. Starts stopped, at 0 %; now_ms starts the first tach interval.
 */
void fan_init(uint32_t now_ms);

/* Fan speed in percent, 0..100 (a larger value is held to 100): the PWM duty. */
void fan_set(uint8_t pct);

/*
 * The fan speed in rpm over the time since the previous fan_rpm() (or fan_init), from the tach pulses counted in it,
 * two pulses a revolution as the stock's fan_rpm_measure 0x0801BC88. The stock calls it every 600 ms; the counter is
 * 16 bits, so the interval must stay short enough for it not to wrap. now_ms must be later than the previous one.
 */
uint32_t fan_rpm(uint32_t now_ms);

/*
 * The fan speed in percent that the stock gives for the module NTC (ntc_dc, 0.1 C, as module_ntc_dc) in fan_by_temp
 * 0x0801BCC0: 0 below 50 C, (T - 50) * 65 / 20 + 30 from 50 to 70 C (T in whole degrees), 95 above 70 C.
 */
uint8_t fan_auto_pct(int32_t ntc_dc);

#endif
