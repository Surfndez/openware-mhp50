#ifndef HEATER_H
#define HEATER_H

#include <stdbool.h>
#include <stdint.h>

/* pwr_select_input 0x08016DF8: the stock's input sources (0x2000083C) */
#define SOURCE_NONE         0u              /* equal codes: neither switch closed */
#define SOURCE_DC           1u              /* PC6 = 1 */
#define SOURCE_USB          2u              /* PC7 = 1 */

/* What the heater is doing (the stock's phase 0x20000874). */
enum heater_phase {
    HEATER_IDLE,                            /* off */
    HEATER_BURST,                           /* PWM on, SysTick counts the burst down */
    HEATER_RMEAS,                           /* the burst is over, the resistance is being measured */
};

/*
 * Choose the power input as the stock does at boot, and log the choice; set up PB13, PD4 and TIM3 with the heater
 * off. adc_init first. Afterwards heater_check_input() follows the inputs.
 */
void heater_init(void);

/* The input in use, SOURCE_*. */
unsigned heater_source(void);

/*
 * Whether the input in use can heat at all: the DC jack always, USB-C only while a PD contract of at least
 * REGULATOR_VIN_MIN_MV is alive. The voltage that arrives is checked apart from this, against the same floor.
 */
bool heater_input_can_heat(void);

/*
 * Take the input the comparison of heater_init() names now, if it is not the one in use: a DC jack switched on after
 * boot is picked up without a restart, which the stock does not do. Switches nothing while the heater is busy, and
 * the caller must keep it out of a run. Logs only when the input changes.
 */
void heater_check_input(void);

/* pwr_read_vin_mV 0x08015E00: one conversion of the chosen input's channel (PC3 from DC, PA2 otherwise), in mV. */
uint32_t heater_vin_mv(void);

/* From SysTick_Handler every millisecond: the burst countdown and the PD4 toggle every 10 ms. */
void heater_tick_1ms(void);

/* Heater off at once: CCR4 = 0, PB1 a GPIO output at 0, PB13 = 0; a burst or a measurement under way is dropped. */
void heater_off(void);

/*
 * The resistance measured in idle, as the stock measures it before heating (plate_rmeas 0x08025320 with
 * heater_test_pulse 0x080168BC): PB13 = 1 and a pulse of about 10 us at CCR4 = 5, V1 30 ms later, PB13 = 0, V2 30 ms
 * later. Stores and returns it, 0.01 ohm, 0 outside 2.00-10.00 ohm. Takes about 60 ms, calling board_idle() while it
 * waits; from HEATER_IDLE only.
 */
uint16_t heater_rmeas_idle(void);

/*
 * The resistance of a soldering iron adapter's tip (enum module_class SA80 to SA245), as the stock measures it
 * (adapter_rmeas 0x08025400, FUN_08026500): V1 with PB13 = 1 and a pulse of about 10 us at CCR4 = 5, the lines in
 * LINES_TIP, 40 ms later; V2 with PB13 = 0, the lines in LINES_RES, 30 ms later, on PC5, or on PB0 for the SA245,
 * which has no V1. Stores and returns it, 0.01 ohm, 0 outside 2.00-10.00 ohm or with V2 at 4001 or more - a sanity
 * range only; the window the stock accepts a tip in at the start is heater_adapter_r_accepted(). Takes about
 * 75 ms, calling board_idle() while it waits; from HEATER_IDLE, or from HEATER_RMEAS in place of heater_end_burst():
 * either way it ends in HEATER_IDLE with PB13 = 0 and the lines in LINES_RES.
 */
uint16_t heater_rmeas_adapter(uint8_t cls);

/*
 * Whether r, 0.01 ohm, is inside the window the stock accepts a tip of the class cls in at the start of heating
 * (docs/mhp50.md 5): 4.00-6.50 ohm for the SA80, 2.00-6.50 ohm for the SA115, SA210 and SA245. Not the protection
 * of a run, which is the stock's wider 2.00-7.00 ohm (adapter_fault_flags 0x08026644, kept in regulator.c).
 */
bool heater_adapter_r_accepted(uint8_t cls, uint16_t r);

/* A burst is over and nothing is to be measured: PB13 = 0 and HEATER_IDLE again. From HEATER_RMEAS. */
void heater_end_burst(void);

/*
 * The start of a run, after heater_rmeas_idle() or heater_rmeas_adapter(): the duty limit from vin_mv and that
 * resistance, as the stock enters Heat (ui_task_75ms 0x080176A0); VIN sampling asked for, as ui_heat_screen
 * 0x08027090 does. cls is the module class (enum module_class): a soldering iron adapter gets the duty and the watts
 * of its own power model and the power limit of its class, a plate the plate's.
 */
void heater_begin(uint32_t vin_mv, uint8_t cls);

/* Ask for the next VIN sampling during bursts (plate_vin_sample_req 0x0801CE38). */
void heater_request_vin_sampling(void);

/*
 * Drop the peak VIN the duty limit is worked out from. The stock keeps that peak from boot on, which is right for
 * one input that never changes; here the input is picked again on the fly and a PD charger can lower its voltage,
 * and a peak of the voltage that is gone would hold the duty far below what the plate may take.
 */
void heater_forget_vin_peak(void);

/*
 * plate_vin_sampling 0x0801DC80, during a burst: 5 VIN samples 100 ms apart, then the duty limit from the peak VIN
 * sampled since the plate was switched on (it only grows, as the stock's).
 */
void heater_vin_sampling(uint32_t now_ms);

/* A burst of ms milliseconds at the limited duty, PB13 = 1; from HEATER_IDLE only. */
void heater_burst(uint32_t ms);

/* End the burst under way at the next millisecond (heater_cut_ontime 0x08016868). */
void heater_cut(void);

enum heater_phase heater_phase(void);

/*
 * plate_rmeas_after_pulse 0x08015CF0, in HEATER_RMEAS, called again and again: true when the measurement is over,
 * the resistance stored and the heater back in HEATER_IDLE.
 */
bool heater_rmeas_step(uint32_t now_ms);

/* The last measured heater resistance in 0.01 ohm, 0 when not valid (outside 2.00-10.00 ohm) or none since boot. */
uint16_t heater_resistance(void);

/* The PWM duty a burst runs at now, percent. */
uint8_t heater_duty_pct(void);

/*
 * The watts the plate takes this second: V^2 / R times the duty during a burst, 0 when no burst is on or R is unknown;
 * an adapter's tip takes V^2 / R times (1 - k) d^2 + k d, d the duty and k of its class.
 */
uint32_t heater_power_w(void);          /* of a burst; over a regulator period it is this x regulator_output_pct() */

/*
 * The watts the input allows the plate: the DC setting, the power of the PD contract on USB-C, 0 without a contract.
 * For an adapter class (SA80 to SA245) the lesser of that and what the class takes: 36, 30, 60 and 140 W.
 */
uint32_t heater_power_limit_w(uint8_t cls);

#endif
