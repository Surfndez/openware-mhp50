/*
 * A software I2C bus on two open drain pins of one port, as the stock does it for the accelerometer (the sequences of
 * its accel_read_reg, 0x0800321C in the Miniware bootloader and its twin 0x0801E1D4 in the application, and of
 * accel_write_reg 0x0801E31E) with 2 us half periods, about 250 kHz. Interrupts stay on, they only stretch a clock
 * phase. A device that does not ACK ends the transfer with a stop.
 */

#include "i2c.h"

#define HALF_US             2u
#define ACK_POLLS           250u            /* 1 us each; the stock polls 251 times */

static void line(const struct i2c_bus *bus, unsigned pin, bool high)
{
    if (high) {
        gpio_set(bus->port, pin);
    } else {
        gpio_clear(bus->port, pin);
    }
}

static bool sda_high(const struct i2c_bus *bus)
{
    return (bus->port->INDR & (1u << bus->sda)) != 0;
}

/* A start, or a repeated start after an ACK with SCL low. */
static void start(const struct i2c_bus *bus)
{
    line(bus, bus->sda, true);
    line(bus, bus->scl, true);
    delay_us(HALF_US);
    line(bus, bus->sda, false);
    delay_us(HALF_US);
    line(bus, bus->scl, false);
    delay_us(HALF_US);
}

static void stop(const struct i2c_bus *bus)
{
    line(bus, bus->scl, false);
    line(bus, bus->sda, false);
    delay_us(HALF_US);
    line(bus, bus->scl, true);
    delay_us(HALF_US);
    line(bus, bus->sda, true);
    delay_us(HALF_US);
}

/* MSB first; SCL is left low. */
static void put_byte(const struct i2c_bus *bus, uint8_t v)
{
    for (unsigned i = 0; i < 8u; i++, v = (uint8_t)(v << 1)) {
        line(bus, bus->sda, (v & 0x80u) != 0);
        delay_us(HALF_US);
        line(bus, bus->scl, true);
        delay_us(HALF_US);
        line(bus, bus->scl, false);
    }
}

/* The stock's i2c_wait_ack: SDA released, SCL high, SDA must go low; without an ACK the transfer ends with a stop. */
static bool ack(const struct i2c_bus *bus)
{
    line(bus, bus->sda, true);
    delay_us(HALF_US);
    line(bus, bus->scl, true);
    for (unsigned n = 0; n < ACK_POLLS; n++) {
        delay_us(1);
        if (!sda_high(bus)) {
            line(bus, bus->scl, false);
            return true;
        }
    }
    stop(bus);
    return false;
}

/* MSB first, then an ACK, or a NACK after the last byte. */
static uint8_t get_byte(const struct i2c_bus *bus, bool last)
{
    uint8_t v = 0;

    line(bus, bus->sda, true);
    for (unsigned i = 0; i < 8u; i++) {
        line(bus, bus->scl, false);
        delay_us(HALF_US);
        line(bus, bus->scl, true);
        delay_us(HALF_US);
        v = (uint8_t)(v << 1 | (sda_high(bus) ? 1u : 0u));
    }
    line(bus, bus->scl, false);
    line(bus, bus->sda, last);
    delay_us(HALF_US);
    line(bus, bus->scl, true);
    delay_us(HALF_US);
    line(bus, bus->scl, false);
    return v;
}

/* A start, the address with the direction bit, and its ACK. */
static bool address(const struct i2c_bus *bus, uint8_t addr, bool read)
{
    start(bus);
    put_byte(bus, (uint8_t)(addr << 1 | (read ? 1u : 0u)));
    return ack(bus);
}

/* A byte and its ACK. */
static bool send(const struct i2c_bus *bus, uint8_t v)
{
    put_byte(bus, v);
    return ack(bus);
}

/* The RCC bit of the port the bus is on: the module is told the port, so it does not know which one it is. */
static uint32_t port_clock(const GPIO_TypeDef *port)
{
    return port == GPIOA ? RCC_IOPAEN : port == GPIOB ? RCC_IOPBEN : port == GPIOC ? RCC_IOPCEN : RCC_IOPDEN;
}

void i2c_init(const struct i2c_bus *bus)
{
    RCC->APB2PCENR |= port_clock(bus->port);
    gpio_set(bus->port, bus->scl);
    gpio_set(bus->port, bus->sda);
    gpio_cfg(bus->port, bus->scl, GPIO_OUT_OD);
    gpio_cfg(bus->port, bus->sda, GPIO_OUT_OD);
}

bool i2c_write_reg(const struct i2c_bus *bus, uint8_t addr, uint8_t reg, uint8_t v)
{
    if (!address(bus, addr, false) || !send(bus, reg) || !send(bus, v)) {
        return false;
    }
    stop(bus);
    return true;
}

bool i2c_write_reg_bytes(const struct i2c_bus *bus, uint8_t addr, uint8_t reg, const uint8_t *buf, unsigned n)
{
    if (!address(bus, addr, false) || !send(bus, reg)) {
        return false;
    }
    for (unsigned i = 0; i < n; i++) {
        if (!send(bus, buf[i])) {
            return false;
        }
    }
    stop(bus);
    return true;
}

bool i2c_read_reg_bytes(const struct i2c_bus *bus, uint8_t addr, uint8_t reg, uint8_t *buf, unsigned n)
{
    if (!address(bus, addr, false) || !send(bus, reg)) {
        return false;
    }
    if (!address(bus, addr, true)) {
        return false;
    }
    for (unsigned i = 0; i < n; i++) {
        buf[i] = get_byte(bus, i + 1u == n);
    }
    stop(bus);
    return true;
}

bool i2c_read_reg(const struct i2c_bus *bus, uint8_t addr, uint8_t reg, uint8_t *v)
{
    return i2c_read_reg_bytes(bus, addr, reg, v, 1u);
}
