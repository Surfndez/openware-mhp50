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

/* PB12, the module's 1-Wire line, released (open drain, high); the CRC unit clocked. adc_init first. */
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

#endif
