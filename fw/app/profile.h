/*
 * Temperature profiles in G-code, and a runner that walks the setpoint timeline by time only.
 *
 * The format is the subset of the Ukuetis kiln controller G-code that fits a hot plate. T is a
 * temperature in C, H, M and C in the time arguments are hours, minutes and seconds:
 *   P001 <name>                       profile name, the rest of the line up to ';'
 *   K203 S<T> R<T per hour>           ramp to S at a rate; R0 = jump at once
 *   K203 S<T> [H<h>] [M<min>] [C<s>]  ramp to S in the sum of the times given
 *   K107 S<T> [H<h>] [M<min>] [C<s>]  jump to S, then hold for the sum of the times given
 *   K201 S<T>                         setpoint off until the measured temperature is at most S, then
 *                                     go on; passes at once on a cold plate
 *   M200 S<0..100>                  fan speed in percent, a zero-time step
 *   K150                              a beep, a zero-time step; words without digits may follow
 *   M150 R<0..255> G<0..255> B<0..255>
 *                                     LED colour, a zero-time step; a letter left out is 0
 *   P150 D<T> | P<percent>            tolerance, parsed and stored
 *   P106 S<T>                         temperature ceiling of the profile, parsed and stored
 * Any other command is skipped, as Ukuetis does; a command above that fails its checks rejects the whole file.
 */

#ifndef PROFILE_H
#define PROFILE_H

#include <stdbool.h>
#include <stdint.h>

#define PROFILE_MAX_TEXT    4096u       /* bytes in a file */
#define PROFILE_MAX_STEPS   32u
#define PROFILE_NAME_LEN    32u         /* with the terminating zero */

/* What profile_tick() stores as the setpoint when the profile is over: heating off. */
#define PROFILE_SETPOINT_OFF    INT16_MIN

enum profile_step_kind {
    PROFILE_RAMP_RATE,                  /* arg: rate, 0.001 C/h */
    PROFILE_RAMP_TIME,                  /* arg: duration, ms */
    PROFILE_JUMP,                       /* arg unused */
    PROFILE_HOLD,                       /* arg: duration, ms */
    PROFILE_WAIT,                       /* target_dc: the temperature to wait for; not driven by time */
    PROFILE_FAN,                        /* arg: percent; takes no time, has no target_dc */
    PROFILE_BEEP,                       /* takes no time, has no target_dc */
    PROFILE_LED,                        /* arg: R << 16 | G << 8 | B; takes no time, has no target_dc */
};

struct profile_step {
    uint8_t kind;                       /* enum profile_step_kind */
    uint16_t line;                      /* source line, from 1 */
    int16_t target_dc;                  /* 0.1 C */
    uint32_t arg;
};

struct profile {
    char name[PROFILE_NAME_LEN];
    int16_t p106_dc;                    /* 0.1 C, 0 = none */
    uint16_t tol;                       /* P150: 0.1 C, or 0.1 % when tol_is_pct; 0 with no P150 */
    uint8_t tol_is_pct;
    uint8_t n_steps;
    uint16_t err_line;                  /* after a failed profile_parse(): the offending line, 0 when none is to blame */
    struct profile_step step[PROFILE_MAX_STEPS];
};

struct profile_run {
    const struct profile *prof;
    uint32_t t0_ms;                     /* start of the current step */
    uint32_t dur_ms;                    /* length of the current step */
    int16_t from_dc;                    /* setpoint at the start of the current step */
    uint8_t idx;                        /* current step; n_steps when over */
    bool begun;                         /* the current step has started */
    uint8_t fan_pct;                    /* fan speed commanded now; 0 at the start and after the end */
    uint8_t led[3];                     /* LED colour R, G, B commanded now; off at the start and after the end */
    uint8_t beeps;                      /* beeps requested during the last profile_tick() */
};

enum profile_state {
    PROFILE_RUNNING,
    PROFILE_FINISHED,
};

/*
 * Parse the text (len bytes, no terminator needed) into *p. Logs the result. On false *p is
 * incomplete and must not be used, except p->err_line, the line it rejects.
 */
bool profile_parse(const char *text, uint32_t len, struct profile *p);

/*
 * Begin the run at now_ms, the first step starting from start_dc. Refuses and returns the line of
 * the offending step when a target lies above min(max_dc, p106), a setpoint target below min_dc (a K201
 * threshold may be lower) or a step would last longer than 2^32 ms; returns 0 when started. The
 * planned time in the log leaves the waits out and takes the step after a wait to start from the
 * wait's temperature.
 */
uint16_t profile_start(struct profile_run *run, const struct profile *p,
                       int16_t min_dc, int16_t max_dc, int16_t start_dc, uint32_t now_ms);

/*
 * Store the setpoint (0.1 C) for now_ms, or PROFILE_SETPOINT_OFF once over or while a K201 wait
 * lasts (the state is then PROFILE_RUNNING). measured_dc is the plate temperature now; the step
 * after a wait starts from it, at the tick the wait passes. Steps up to now_ms run in order, fan,
 * beep and LED steps included: afterwards run->fan_pct is the fan to apply, run->led the LED
 * colour and run->beeps the number of beeps to sound. Hardware is not touched here. now_ms must
 * not be earlier than the now_ms given to profile_start.
 */
enum profile_state profile_tick(struct profile_run *run, uint32_t now_ms, int16_t measured_dc, int16_t *setpoint_dc);

#endif
