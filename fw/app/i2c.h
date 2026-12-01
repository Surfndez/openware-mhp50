#ifndef I2C_H
#define I2C_H

#include <stdbool.h>
#include <stdint.h>

#include "board.h"

/* A software I2C bus: two pins of one GPIO port, both open drain, pull-ups outside. */
struct i2c_bus {
    GPIO_TypeDef *port;
    uint8_t scl;                            /* pin number, 0..15 */
    uint8_t sda;
};

/* Enable the clock of the bus's port, release both lines (1) and make them open drain. */
void i2c_init(const struct i2c_bus *bus);

/* Every transfer takes the 7-bit device address. Each returns false when the device does not ACK; a transfer that
 * lost an ACK ends with a stop, so the bus is left free. */
bool i2c_write_reg(const struct i2c_bus *bus, uint8_t addr, uint8_t reg, uint8_t v);
bool i2c_read_reg(const struct i2c_bus *bus, uint8_t addr, uint8_t reg, uint8_t *v);

#endif
