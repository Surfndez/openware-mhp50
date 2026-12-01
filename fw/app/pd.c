/*
 * The USB-C controller ET7301B, a clone of the FUSB302B with the same register map, on a software I2C bus:
 * PB6 = SCL, PB7 = SDA, 7-bit address 0x22 (the stock's fusb302_init 0x0801BD24). INT_N is PB4; it is not used here.
 *
 * The plate is only a sink, so Switches0 never gets PU_EN1/PU_EN2 (bits 7:6, a pull-up on CC) or VCONN_CC1/CC2
 * (bits 5:4, VCONN on CC): the values written here have PDWN1 and PDWN2 (Rd) and one measure bit, nothing else.
 */

#include "pd.h"
#include "board.h"
#include "i2c.h"
#include "log.h"

#define PIN_SCL             6               /* PB6 */
#define PIN_SDA             7               /* PB7 */

#define ADDR                0x22u
#define REG_DEVICE_ID       0x01u
#define REG_SWITCHES0       0x02u
#define REG_POWER           0x0Bu
#define REG_RESET           0x0Cu
#define REG_STATUS0         0x40u

#define RESET_SW_PD         0x03u           /* SW_RES and PD_RESET: the chip's registers and the PD logic, no message */
#define POWER_ALL           0x0Fu           /* bandgap, receiver, measure block and oscillator on */
#define SWITCHES0_MEAS_CC1  0x07u           /* PDWN1, PDWN2, MEAS_CC1 */
#define SWITCHES0_MEAS_CC2  0x0Bu           /* PDWN1, PDWN2, MEAS_CC2 */
#define BC_LVL_MASK         0x03u           /* Status0 bits 1:0 */
#define CC_SETTLE_MS        2u              /* the measure block needs a millisecond or more on one CC line */

static const struct i2c_bus bus = { GPIOB, PIN_SCL, PIN_SDA };

/* Point the measure block at one CC line, let it settle and read its BC_LVL; false when the chip stopped answering. */
static bool measure(uint8_t switches0, uint8_t *level)
{
    uint8_t status;

    if (!i2c_write_reg(&bus, ADDR, REG_SWITCHES0, switches0)) {
        return false;
    }
    delay_ms(CC_SETTLE_MS);
    if (!i2c_read_reg(&bus, ADDR, REG_STATUS0, &status)) {
        return false;
    }
    *level = status & BC_LVL_MASK;
    return true;
}

bool pd_init(void)
{
    uint8_t id, cc1, cc2;

    i2c_init(&bus);
    if (!i2c_read_reg(&bus, ADDR, REG_DEVICE_ID, &id)) {
        log_printf("pd: no ACK from 0x%02x on PB6/PB7\n", ADDR);
        return false;
    }
    log_printf("pd: device id 0x%02x\n", id);

    if (!i2c_write_reg(&bus, ADDR, REG_RESET, RESET_SW_PD)) {
        log_printf("pd: reset not acknowledged\n");
        return false;
    }
    delay_ms(50);
    if (!i2c_write_reg(&bus, ADDR, REG_POWER, POWER_ALL) || !measure(SWITCHES0_MEAS_CC1, &cc1)) {
        log_printf("pd: lost the chip after reset\n");
        return false;
    }
    if (!measure(SWITCHES0_MEAS_CC2, &cc2)) {
        log_printf("pd: lost the chip after reset\n");
        return false;
    }
    log_printf("pd: BC_LVL cc1 %u cc2 %u\n", cc1, cc2);
    return true;
}
