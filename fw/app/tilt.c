/*
 * The accelerometer SC7A20 on a software I2C bus, PB10 = SCL and PB11 = SDA, both open drain (docs/mhp50.md 2, 3),
 * and the stock's tilt protection OVER TURN!:
 *   - init as the stock's accel_init 0x08015FC8: both lines open drain at 1, WHO_AM_I (0x0F) must read 0x11, then
 *     CTRL_REG1..5 (0x20..0x24) = 0x57, 0, 0, 0x08, 0: 100 Hz, X, Y and Z on, high resolution, +-2 g;
 *   - X, Y and Z as the Miniware bootloader reads them for the stock (its service op 3, accel_read_xyz 0x080022F4):
 *     the high byte and then the low byte of each axis, one register a transfer, (H << 8 | L) >> 4, 1024 a g;
 *   - tilt_check 0x08015F00 every 200 ms: each axis filtered as s = s - s / 2 + v (twice the mean, from twice the first
 *     reading), the plate tilted when |x| or |y| > sin 30 deg * 1024 = 512 or z < -cos 30 deg * 1024 = -886
 *     (TiltAngle 30 by default, tilt_set_threshold 0x08015FDC); tilted three checks in a row is OVER TURN!.
 * The stock does not check that a read was answered; here a read without an ACK is "no sensor".
 * The bus follows the stock's sequences with 2 us half periods, about 250 kHz; interrupts stay on, they only stretch a
 * clock phase.
 */

#include "tilt.h"
#include "board.h"
#include "log.h"

#define PIN_SCL             10              /* PB10 */
#define PIN_SDA             11              /* PB11 */

#define ADDR_WRITE          0x32u
#define ADDR_READ           0x33u
#define REG_WHO_AM_I        0x0Fu
#define WHO_AM_I            0x11u
#define REG_CTRL1           0x20u
#define REG_OUT_X_L         0x28u           /* then X_H, Y_L, Y_H, Z_L, Z_H */

#define HALF_US             2u
#define ACK_POLLS           250u            /* 1 us each; the stock polls 251 times */

#define TILT_XY             512             /* sin 30 deg * 1024, truncated as the stock's float */
#define TILT_Z              886             /* cos 30 deg * 1024 */
#define TILT_CHECKS         3u

static const uint8_t ctrl[] = { 0x57, 0x00, 0x00, 0x08, 0x00 };   /* CTRL_REG1..5 */

static bool present;
static bool first = true;                   /* 0x200000CC */
static uint8_t tilted;                      /* 0x200000CD */
static int32_t filtered[3];                 /* 0x200000D4..0x200000DC */

static void line(unsigned pin, bool high)
{
    if (high) {
        gpio_set(GPIOB, pin);
    } else {
        gpio_clear(GPIOB, pin);
    }
}

static bool sda_high(void)
{
    return (GPIOB->INDR & (1u << PIN_SDA)) != 0;
}

/* A start, or a repeated start after an ACK with SCL low. */
static void i2c_start(void)
{
    line(PIN_SDA, true);
    line(PIN_SCL, true);
    delay_us(HALF_US);
    line(PIN_SDA, false);
    delay_us(HALF_US);
    line(PIN_SCL, false);
    delay_us(HALF_US);
}

static void i2c_stop(void)
{
    line(PIN_SCL, false);
    line(PIN_SDA, false);
    delay_us(HALF_US);
    line(PIN_SCL, true);
    delay_us(HALF_US);
    line(PIN_SDA, true);
    delay_us(HALF_US);
}

/* MSB first; SCL is left low. */
static void i2c_write(uint8_t v)
{
    for (unsigned i = 0; i < 8u; i++, v = (uint8_t)(v << 1)) {
        line(PIN_SDA, (v & 0x80u) != 0);
        delay_us(HALF_US);
        line(PIN_SCL, true);
        delay_us(HALF_US);
        line(PIN_SCL, false);
    }
}

/* The stock's i2c_wait_ack: SDA released, SCL high, SDA must go low; without an ACK the transfer ends with a stop. */
static bool i2c_ack(void)
{
    line(PIN_SDA, true);
    delay_us(HALF_US);
    line(PIN_SCL, true);
    for (unsigned n = 0; n < ACK_POLLS; n++) {
        delay_us(1);
        if (!sda_high()) {
            line(PIN_SCL, false);
            return true;
        }
    }
    i2c_stop();
    return false;
}

/* MSB first, then an ACK, or a NACK after the last byte. */
static uint8_t i2c_read(bool last)
{
    uint8_t v = 0;

    line(PIN_SDA, true);
    for (unsigned i = 0; i < 8u; i++) {
        line(PIN_SCL, false);
        delay_us(HALF_US);
        line(PIN_SCL, true);
        delay_us(HALF_US);
        v = (uint8_t)(v << 1 | (sda_high() ? 1u : 0u));
    }
    line(PIN_SCL, false);
    line(PIN_SDA, last);
    delay_us(HALF_US);
    line(PIN_SCL, true);
    delay_us(HALF_US);
    line(PIN_SCL, false);
    return v;
}

/* accel_read_reg 0x0800321C (the bootloader) and its twin 0x0801E1D4: one register. */
static bool read_reg(uint8_t reg, uint8_t *v)
{
    i2c_start();
    i2c_write(ADDR_WRITE);
    if (!i2c_ack()) {
        return false;
    }
    i2c_write(reg);
    if (!i2c_ack()) {
        return false;
    }
    i2c_start();
    i2c_write(ADDR_READ);
    if (!i2c_ack()) {
        return false;
    }
    *v = i2c_read(true);
    i2c_stop();
    return true;
}

/* 0x0801E31E: one register. */
static bool write_reg(uint8_t reg, uint8_t v)
{
    i2c_start();
    i2c_write(ADDR_WRITE);
    if (!i2c_ack()) {
        return false;
    }
    i2c_write(reg);
    if (!i2c_ack()) {
        return false;
    }
    i2c_write(v);
    if (!i2c_ack()) {
        return false;
    }
    i2c_stop();
    return true;
}

bool tilt_init(void)
{
    uint8_t id = 0;

    RCC->APB2PCENR |= RCC_IOPBEN;
    gpio_set(GPIOB, PIN_SCL);
    gpio_set(GPIOB, PIN_SDA);
    gpio_cfg(GPIOB, PIN_SCL, GPIO_OUT_OD);
    gpio_cfg(GPIOB, PIN_SDA, GPIO_OUT_OD);

    present = read_reg(REG_WHO_AM_I, &id) && id == WHO_AM_I;
    for (unsigned i = 0; present && i < sizeof ctrl; i++) {
        present = write_reg((uint8_t)(REG_CTRL1 + i), ctrl[i]);
    }
    if (present) {
        log_printf("tilt: SC7A20 set up\n");
    } else {
        log_printf("tilt: no SC7A20 (WHO_AM_I 0x%02x)\n", id);
    }
    return present;
}

bool tilt_read(int16_t xyz[3])
{
    for (unsigned a = 0; a < 3u; a++) {
        uint8_t hi, lo;

        if (!present || !read_reg((uint8_t)(REG_OUT_X_L + 2u * a + 1u), &hi)
            || !read_reg((uint8_t)(REG_OUT_X_L + 2u * a), &lo)) {
            return false;
        }
        xyz[a] = (int16_t)((int16_t)(hi << 8 | lo) >> 4);
    }
    return true;
}

void tilt_restart(void)
{
    first = true;
    tilted = 0;
}

enum tilt_state tilt_check(void)
{
    int16_t v[3], f[3];

    if (!tilt_read(v)) {
        return TILT_NO_SENSOR;
    }
    for (unsigned a = 0; a < 3u; a++) {
        filtered[a] = first ? 2 * v[a] : filtered[a] - filtered[a] / 2 + v[a];
        f[a] = (int16_t)(filtered[a] / 2);
    }
    first = false;
    if (f[0] > TILT_XY || f[0] < -TILT_XY || f[1] > TILT_XY || f[1] < -TILT_XY || f[2] < -TILT_Z) {
        if (tilted >= TILT_CHECKS - 1u) {
            return TILT_OVER;
        }
        tilted++;
    } else {
        tilted = 0;
    }
    return TILT_OK;
}
