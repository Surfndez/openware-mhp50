/*
 * What the command channel (scpi.c) asks of the interface in main.c: what the plate is doing, in the numbers and the
 * words of its own screen, and the manual setpoint, the starts, the stop and the settings, which go the ways the
 * buttons go. From the main loop only.
 */

#ifndef UI_H
#define UI_H

#include <stdbool.h>
#include <stdint.h>

#include "module.h"

enum ui_run {
    UI_RUN_IDLE,                            /* no run, and neither of the two screens below */
    UI_RUN_HEAT,                            /* manual heating going */
    UI_RUN_PROG,                            /* a program going */
    UI_RUN_END,                             /* the screen that says how a run ended is open */
    UI_RUN_DISK,                            /* the disk mode is open: the computer has the volume */
};

enum ui_input {
    UI_INPUT_NONE,
    UI_INPUT_DC,                            /* the jack */
    UI_INPUT_USB,                           /* USB-C without a PD contract */
    UI_INPUT_PD,                            /* USB-C with one */
};

struct ui_status {
    enum ui_run run;
    struct module module;                   /* in the socket, as the last reading of the sensors found it */
    bool temp_known;                        /* a plate is in the socket, or an adapter whose tip reads: the glass shows its temperature */
    int16_t temp_dc;                        /* the plate, 0.1 C */
    bool heating;                           /* the regulator drives the plate to setpoint_dc (no K201 wait) */
    int16_t setpoint_dc;
    uint16_t power_w;                       /* the two lines of watts of the glass: the plate takes now, 0 when */
    uint16_t available_w;                   /* nothing heats; and the input can give */
    enum ui_input input;
    uint32_t vin_mv;                        /* as the last reading of the sensors found it */
    const char *file;                      /* the program file of the run going or ended, as the list keeps its
                                               name; "" for manual heating and outside a run */
    unsigned step, steps;                   /* the step of a program going, from 1, and how many; 0 otherwise */
    uint32_t elapsed_s;                     /* of the run going, or the length of the run on the end screen */
    const char *title;                      /* the bars of the last screen built, as the glass and the screen line */
    const char *msg;                        /* of the log show them: the title with its right part, the message */
    const char *msg_right;                  /* and its right part apart ("" when none) */
    const char *block;                      /* why manual heating would not start now, as the glass words it; "" */
};

void ui_status(struct ui_status *st);

enum ui_run ui_run(void);

/* The highest setpoint the module in the socket takes, 0.1 C. */
int16_t ui_max_dc(void);

/* The setpoint of manual heating, 0.1 C, kept within what the module in the socket takes: what ui_heat() starts at,
 * and the manual heating going heats to it from now on, as the buttons of its screen move it. */
void ui_set_manual(int16_t dc);
int16_t ui_manual(void);

/*
 * Manual heating at that setpoint: the manual heating screen opens and the start goes as its right hold starts it.
 * NULL when it heats, else the words the screen gives for the refusal. Not during a run, nor in the disk mode: the
 * caller refuses those.
 */
const char *ui_heat(void);

/* The program of file index of the list starts as the right hold on its row starts it; NULL or the refusal's words as
 * above, with the same two cases left to the caller. */
const char *ui_run_program(unsigned index);

/* The run going stops as the right hold stops it; nothing when there is none. */
void ui_stop(void);

/* A setting (enum setting) takes v, applied and stored at once as the settings screen keeps a value. Not during a
 * run: the caller refuses that, as the plate's screens do. */
void ui_setting(uint8_t s, int16_t v);

#endif
