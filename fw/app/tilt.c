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
 * The bus itself is fw/app/i2c.c.
 */

#include "tilt.h"
#include "board.h"
#include "i2c.h"
#include "log.h"

#define PIN_SCL             10              /* PB10 */
#define PIN_SDA             11              /* PB11 */

#define ADDR                0x19u           /* 7 bit; the stock writes 0x32 and reads 0x33 */
#define REG_WHO_AM_I        0x0Fu
#define WHO_AM_I            0x11u
#define REG_CTRL1           0x20u
#define REG_OUT_X_L         0x28u           /* then X_H, Y_L, Y_H, Z_L, Z_H */

#define TILT_XY             512             /* sin 30 deg * 1024, truncated as the stock's float */
#define TILT_Z              886             /* cos 30 deg * 1024 */
#define TILT_CHECKS         3u

static const uint8_t ctrl[] = { 0x57, 0x00, 0x00, 0x08, 0x00 };   /* CTRL_REG1..5 */

static bool present;
static bool first = true;                   /* 0x200000CC */
static uint8_t tilted;                      /* 0x200000CD */
static int32_t filtered[3];                 /* 0x200000D4..0x200000DC */

static const struct i2c_bus bus = { GPIOB, PIN_SCL, PIN_SDA };

bool tilt_init(void)
{
    uint8_t id = 0;

    i2c_init(&bus);

    present = i2c_read_reg(&bus, ADDR, REG_WHO_AM_I, &id) && id == WHO_AM_I;
    for (unsigned i = 0; present && i < sizeof ctrl; i++) {
        present = i2c_write_reg(&bus, ADDR, (uint8_t)(REG_CTRL1 + i), ctrl[i]);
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

        if (!present || !i2c_read_reg(&bus, ADDR, (uint8_t)(REG_OUT_X_L + 2u * a + 1u), &hi)
            || !i2c_read_reg(&bus, ADDR, (uint8_t)(REG_OUT_X_L + 2u * a), &lo)) {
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
