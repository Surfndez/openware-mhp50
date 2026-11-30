#ifndef TILT_H
#define TILT_H

#include <stdbool.h>
#include <stdint.h>

enum tilt_state {
    TILT_OK,
    TILT_OVER,                              /* OVER TURN!: tilted beyond 30 degrees three checks in a row */
    TILT_NO_SENSOR,                         /* the accelerometer did not answer */
};

/* PB10/PB11 open drain at 1, then the stock's accel_init: true when the SC7A20 answered and is set up. Logs it. */
bool tilt_init(void);

/* X, Y and Z, 1024 a g, read as the stock reads them; false when the chip does not answer (or did not at init). */
bool tilt_read(int16_t xyz[3]);

/* Start the tilt filter again: the next tilt_check() begins from its own reading. */
void tilt_restart(void);

/* tilt_check 0x08015F00, every 200 ms. */
enum tilt_state tilt_check(void);

#endif
