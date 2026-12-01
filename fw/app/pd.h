#ifndef PD_H
#define PD_H

#include <stdbool.h>

/* The USB-C controller ET7301B (a FUSB302B clone) on a software I2C bus, PB6 = SCL, PB7 = SDA, address 0x22.
 * Reads Device ID, resets the chip, powers its measuring blocks and logs the voltage level the chip sees on CC1 and
 * on CC2. Never drives the CC lines. True when the chip answered; logs either way, about 55 ms at most. */
bool pd_init(void);

#endif
