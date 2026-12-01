/* The settings of the user: kept in the last flash page of the application, applied to the hardware as they change. */

#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdint.h>

enum setting {
    SETTING_BACKLIGHT,                      /* 1..9, step 1 */
    SETTING_BEEP,                           /* 0..1 */
    SETTING_DC_POWER_W,                     /* 36..150 W, the heater's limit on the DC jack */
    SETTING_PD_POWER_W,                     /* 0..140 W, limit on a USB PD contract, 0 = none of its own, the whole power of the contract */
    SETTING_TIP_OFFSET_DC,                  /* -200..200 in 0.1 C, step 5, added to the plate temperature */
    SETTING_TILT,                           /* 0..1: off takes the tilt sensor out of the start checks and the run */
    SETTING_PRESET_1,                       /* 50..350 C in 0.1 C, step 5 C: what manual heating offers before the buttons */
    SETTING_PRESET_2,
    SETTING_PRESET_3,
    SETTING_PRESET_4,
    SETTING_COUNT,
};

/* The settings screen lists the settings before this one; the presets have a screen of their own. */
#define SETTING_SHOWN       SETTING_PRESET_1

/* At start: the stored page, or the defaults if there is none; every setting is applied. */
void settings_load(void);

int16_t settings_get(uint8_t s);

/* Clamped to the range and applied at once; it is stored by settings_save(). */
void settings_set(uint8_t s, int16_t v);

int16_t settings_min(uint8_t s);
int16_t settings_max(uint8_t s);
int16_t settings_step(uint8_t s);

/* "Backlight", "Beep", "DC power", "PD power", "Tip offset", "Tilt"; the presets are named for the table only,
 * their screen writes the temperature itself. */
const char *settings_name(uint8_t s);

/* The value in words ("7", "on", "90 W", "-2.5 C"), at most 8 characters with the NUL; returns the end of the
 * string. The settings screen is the only caller, so it is never asked for a preset. */
char *settings_value(uint8_t s, char *out);

/* Writes the page unless it already holds these values. Stops instruction fetch while it writes: main loop only. */
void settings_save(void);

#endif
