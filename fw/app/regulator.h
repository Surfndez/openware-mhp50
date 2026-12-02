#ifndef REGULATOR_H
#define REGULATOR_H

#include <stdbool.h>
#include <stdint.h>
#include "module.h"

/* Why the heating may not start or must stop: the stock's fault flags that stop it (app_status_200ms 0x08025884). */
enum regulator_fault {
    REGULATOR_OK,
    REGULATOR_NO_PLATE,                     /* NO PLATE!: PC5 above 4000 twice, or R outside 2.00-7.00 ohm three times */
    REGULATOR_OVER_TURN,                    /* OVER TURN!: tilted beyond 30 degrees three times */
    REGULATOR_BODY_HOT,                     /* BODY HIGHT!: the module NTC above 80.0 C twice */
    REGULATOR_LOW_VOLTAGE,                  /* LOW VOLT!: VIN below 8000 mV twice, below 4500 mV once, or the
                                               input unable to heat four checks running (a lost PD contract) */
    REGULATOR_NO_TILT,                      /* the accelerometer does not answer: no tilt check, no heating */
    /* An adapter's own, adapter_fault_flags 0x08026644 and one more. */
    REGULATOR_NO_TIP,                       /* R outside 2.00-7.00 ohm in a measurement of the run, the stock's window
                                               of adapter_fault_flags (at the start: outside the window of the class,
                                               heater_adapter_r_accepted) */
    REGULATOR_TIP_OPEN,                     /* PC5 above 4000 in two readings in a row; ours: a tip below -40.0 C in
                                               one reading, a shorted sensor */
    REGULATOR_TIP_PEAK,                     /* ours: PC5 above the top of the class's polynomial, where the reading
                                               falls as the tip heats */
};

#define REGULATOR_VIN_MIN_MV    8000u

/*
 * Start regulating the module m, a plate (by its subtype, enum plate_subtype) or a soldering iron adapter (by its
 * class, SA80 to SA245), at now_ms. REGULATOR_OK when started, else why not:
 *   - REGULATOR_LOW_VOLTAGE unless the input in use can heat (heater_input_can_heat: the DC jack, or USB-C with a
 *     PD contract) and VIN is at least 8000 mV; the heater pins are not touched before this check;
 *   - REGULATOR_NO_TILT when the accelerometer does not answer (a plate only: an adapter has no tilt check);
 *   - REGULATOR_NO_PLATE, for an adapter REGULATOR_NO_TIP, when the resistance measured in idle (heater_rmeas_idle,
 *     about 60 ms; heater_rmeas_adapter, about 75 ms) is outside 2.00-10.00 ohm, and for an adapter outside the
 *     window of its class (4.00-6.50 ohm for the SA80, 2.00-6.50 for the others, heater_adapter_r_accepted).
 * Started, it has the period and the gains of the subtype, a fresh PID and rate history, and the duty limit from VIN
 * and that resistance; the heater is off until the first regulator_tick(). Set the target before it.
 *
 * An adapter is regulated on the temperature, not the rate, by a PID of its own whose output is the next burst in
 * milliseconds, 0-500, and by a loop that times itself: the tip is read, the PID run and the burst given, then 40 ms
 * of pause, and every 30 s the resistance is measured in that pause (adapter_pid 0x080227D0). The boost of constant
 * temperature is a plate's and is ignored.
 */
enum regulator_fault regulator_start(const struct module *m, uint32_t now_ms);

/* Heater off, regulating stopped. */
void regulator_stop(void);

bool regulator_active(void);

/*
 * The target, 0.1 C, reached on the stock's 5-s horizon. boost: the full-power boost of constant temperature
 * (plate_boost_limit 0x0801BA74). cut: a changed target ends the burst under way, as heat_set_target 0x0801466C does.
 */
void regulator_set_target(int16_t dc, bool boost, bool cut);

/* Heating paused (heater off at once) or resumed; the protections go on either way. */
void regulator_enable(bool on);

/* plate_control_tick 0x0801C620; call it as often as the main loop runs, it acts every 2 ms at most. */
void regulator_tick(uint32_t now_ms);

/*
 * The protections, every 200 ms (app_status_200ms 0x08025884); the first fault found, the caller stops the run. VIN
 * below 4500 mV switches the heater off here at once.
 */
enum regulator_fault regulator_check(uint32_t now_ms);

/*
 * The tip of the adapter being regulated as the regulator last read it, at rest between bursts: the temperature the
 * screen shows during a run, since the tip read in the middle of a burst is not a reading. False when no adapter is
 * being regulated.
 */
bool regulator_tip(struct tip_reading *r);

/* The last burst as a percent of the regulator period, at most 100; an adapter's, of its last loop. */
uint8_t regulator_output_pct(void);

#endif
