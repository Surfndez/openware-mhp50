#ifndef PD_H
#define PD_H

#include <stdbool.h>
#include <stdint.h>

#include "pd_msg.h"

/*
 * Blocking, once, at the start: the USB-C controller ET7301B (a FUSB302B clone) on a software I2C bus, PB6 = SCL,
 * PB7 = SDA, address 0x22, and INT_N on PB4 an input with the pull-up. Reads Device ID, resets the chip, powers its
 * measuring blocks, logs the voltage level the chip sees on CC1 and on CC2, and sets it up as a sink. Puts neither an
 * Rp nor VCONN on the CC lines, here or later; the chip's transmitter does drive the CC taken, once pd_start() has
 * run. True when the chip answered; logs either way, about 55 ms at most. Without it there is no PD until the next
 * reset.
 */
bool pd_init(void);

/* Right after pd_init(), with SysTick running: TIM4 at 1 kHz, its interrupt at the lowest priority, the CC search. */
void pd_start(void);

/* From the main loop: the log lines of the events the interrupt queued (it does not log itself). */
void pd_poll(void);

/*
 * Keeps the tick from serving the chip: a service takes a millisecond and more, and inside a 1-Wire bit slot it would
 * hold the line past the 480 us a slave reads as a reset. module.c holds it over each byte and each presence check,
 * about 500 us at a time, and a tick turned away runs the moment the hold goes, so PD is never blind for longer than
 * one of those. Holds do not nest: the first release ends the hold, whoever asked for it.
 */
void pd_hold(bool on);

/*
 * True while a USB PD contract is alive (the sink is ready and a position was granted); then *mv and *ma are the
 * contract's own voltage and current. From the main loop: the three are read with the tick masked, which is enough
 * against the tick and not against an interrupt able to preempt it.
 */
bool pd_contract(uint32_t *mv, uint32_t *ma);

/*
 * The source's capabilities as its last Source_Capabilities gave them, PDO 1 first, into pdo; returns how many there
 * are, 0 while none is known (no PD, or the source forgotten by a Soft_Reset that failed or a CC search). From the
 * main loop, read with the tick masked as pd_contract() does.
 */
unsigned pd_source_caps(uint32_t pdo[PD_MAX_PDO]);

#endif
