#ifndef MODULE_H
#define MODULE_H

#include <stdbool.h>
#include <stdint.h>

/* The stock's module classes (0x20000877) and plate subtypes (0x2000085C), docs/mhp50.md 5. */
enum module_class {
    MODULE_NONE = 0,
    MODULE_PLATE = 1,
    MODULE_SA80 = 2,
    MODULE_SA115 = 3,
    MODULE_SA210 = 4,
    MODULE_SA245 = 5,
};

enum plate_subtype {
    PLATE_UNKNOWN = 0,                      /* the stock reads it with the BS50 line */
    PLATE_BS50 = 1,
    PLATE_AL50 = 2,
    PLATE_BS50_1 = 3,
    PLATE_AL50_1 = 4,
    PLATE_CP50 = 5,
};

#define MODULE_NAME_LEN     20u             /* the name field of the plate EEPROM */

struct module {
    uint8_t cls;                            /* enum module_class */
    uint8_t subtype;                        /* enum plate_subtype; a plate only */
    bool name_valid;                        /* a plate: its EEPROM read back with a matching CRC */
    char name[MODULE_NAME_LEN + 1u];        /* a plate with name_valid: the name from its EEPROM */
};

/* What PB12 and PA3 are driven to, the stock's module_lines_mode 0x08015A12. PB12 high puts the id resistor on PA3,
 * PB12 low the module NTC. */
enum lines_mode {
    LINES_RES = 0,                          /* PB12 push-pull high, PA3 out low: the resistance, V2 */
    LINES_TIP = 1,                          /* PB12 push-pull high, PA3 out high: the tip thermocouple, V1 */
    LINES_NTC = 2,                          /* PB12 push-pull low, PA3 analog: the module NTC, the cold junction */
    LINES_REST = 3,                         /* PB12 open drain high, PA3 analog: 1-Wire at rest, a plate's line */
    LINES_ID = 4,                           /* PB12 push-pull high, PA3 analog: the adapter's id code */
};

/* Drive the two lines as the mode says, then wait 2 ms. The mode stays until the next call. */
void module_lines_mode(unsigned mode);

/* The mode last set: what a reading that borrows the lines goes back to. */
unsigned module_lines_get(void);

/* The lines in LINES_REST (PB12 open drain, high); the CRC unit clocked. adc_init first. */
void module_init(void);

/*
 * Which module is in the socket, as the stock's module_detect_step 0x08016174 tells it, without the resistance. Calls
 * board_idle() between 1-Wire bytes and while it waits.
 */
void module_detect(struct module *m);

/* "SA80", "SA115", "SA210", "SA245" for an adapter class. */
const char *module_adapter_name(uint8_t cls);

/* The module NTC, 0.1 deg C, from the mean code of PA3; 0 outside the stock's table. */
int32_t module_ntc_dc(uint16_t code);

/*
 * The plate temperature, 0.1 deg C, from the mean code of PC5 and the NTC, by the subtype's line; 500.0 above 4000.
 * SETTING_TIP_OFFSET_DC is added to it, the open-thermocouple 500.0 aside, so the screen and the regulator read the
 * same number.
 */
int32_t module_plate_dc(uint8_t subtype, uint16_t code, int32_t ntc_dc);

/* An adapter's tip reading: usable, or why not. Above the parabola's top the reading falls as the tip heats, so a code
 * there is not a temperature. */
enum tip_state {
    TIP_OK,
    TIP_ABOVE_PEAK,                         /* above the class's top code */
    TIP_FAULT,                              /* PC5 4001 or more: open, as plate_tc_to_temp reads it */
    TIP_SHORT,                              /* ours: the reading comes out below -40.0 C, a shorted sensor */
};

struct tip_reading {
    uint16_t pc5;                           /* the mean code of the thermocouple amplifier */
    int32_t ntc_dc;                         /* the module NTC, 0.1 deg C: the cold junction */
    int32_t dc;                             /* the tip, 0.1 deg C; 500.0 whenever state is not TIP_OK */
    enum tip_state state;
};

/*
 * Read the tip of the class cls (SA80 to SA245): PC5 in LINES_TIP, then the module NTC in LINES_NTC, where the lines
 * are left, as the stock leaves them for the burst that follows. The reading is the quadratic polynomial of the class
 * plus the NTC and SETTING_TIP_OFFSET_DC, that 500.0 aside. About 12 ms.
 */
void module_adapter_read(uint8_t cls, struct tip_reading *r);

#endif
