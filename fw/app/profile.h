/*
 * Temperature profiles in G-code, and a runner that walks the setpoint timeline and waits for the
 * plate to reach it.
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
 *   P150 D<T> | P<percent>            tolerance of the waits, 2.0 C by default; D takes 0 to 400.0 C and P
 *                                     0 to 100 %, a percent of the target being at least 1.0 C
 *   P151 C<s>                         settle of a ramp step, 0 to 3600 s, 5 s by default
 *   P152 C<s>                         settle before a hold starts counting, 0 to 3600 s, 20 s by default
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
    uint16_t tol;                       /* P150: 0.1 C up to 400.0, or 0.1 % up to 100 when tol_is_pct; 2.0 C with no P150 */
    uint32_t settle_ramp_ms;            /* P151: inside the tolerance before a ramp step ends */
    uint32_t settle_hold_ms;            /* P152: inside the tolerance before a hold starts counting */
    uint8_t tol_is_pct;
    uint8_t n_steps;
    uint16_t err_line;                  /* after a failed profile_parse(): the offending line, 0 when none is to blame */
    struct profile_step step[PROFILE_MAX_STEPS];
};

/* What the current step is doing, for the screen. */
enum profile_phase {
    PROFILE_PHASE_MOVE,                 /* the setpoint walks by time, or the step takes no time at all */
    PROFILE_PHASE_REACH,                /* past the planned time, still outside the tolerance: run->left_ms before the step gives up */
    PROFILE_PHASE_SETTLE,               /* waiting inside the tolerance: run->left_ms of the settle to go */
    PROFILE_PHASE_HOLD,                 /* the hold time is counting: run->left_ms of it to go */
};

struct profile_run {
    const struct profile *prof;
    uint32_t t0_ms;                     /* start of the current step */
    uint32_t dur_ms;                    /* planned length of the current step */
    uint32_t limit_ms;                  /* since t0_ms: the step gives up then (planned time, 300 s, its settle) */
    uint32_t settle0_ms;                /* start of the settle under way */
    uint32_t hold0_ms;                  /* start of the hold time counting */
    uint32_t left_ms;                   /* of the settle, the hold or the limit, in the phase that has one */
    int16_t from_dc;                    /* setpoint at the start of the current step */
    bool line_waits;                    /* the G-code line of the current step waits for the temperature */
    uint8_t idx;                        /* current step; n_steps when over */
    bool begun;                         /* the current step has started */
    bool heating;                       /* the run heats and can measure the temperature the steps wait for */
    bool waits;                         /* this step waits for the temperature; decided when it begins */
    bool settling;                      /* the measured temperature has been inside the tolerance since settle0_ms */
    bool holding;                       /* the hold time is counting from hold0_ms */
    uint8_t phase;                      /* enum profile_phase */
    uint8_t fan_pct;                    /* fan speed commanded now; 0 at the start and after the end */
    uint8_t led[3];                     /* LED colour R, G, B commanded now; off at the start and after the end */
    uint8_t beeps;                      /* beeps requested during the last profile_tick() */
};

enum profile_state {
    PROFILE_RUNNING,
    PROFILE_FINISHED,
    PROFILE_TOO_SLOW,                   /* the step run->idx did not reach its target within its limit */
};

/*
 * Parse the text (len bytes, no terminator needed) into *p. Logs the result. On false *p is
 * incomplete and must not be used, except p->err_line, the line it rejects.
 */
bool profile_parse(const char *text, uint32_t len, struct profile *p);

/*
 * The planned length of one step in ms when it begins with the setpoint at from_dc: what profile_start
 * adds up and what a step runs by before any wait. A rate ramp may plan longer than 2^32 ms, which
 * profile_start refuses; the screen plans the chart of a run out of the same numbers (fw/app/chart.c).
 */
uint64_t profile_step_ms(const struct profile_step *s, int16_t from_dc);

/*
 * Whether the step carries a target_dc, so the step after it plans from that target: a fan, a beep and
 * an LED step carry none. Only PROFILE_WAIT carries one without driving the setpoint.
 */
bool profile_has_target(uint8_t kind);

/*
 * Begin the run at now_ms, the first step starting from start_dc. heating says the run heats and
 * measured_dc of profile_tick() is a real temperature: its steps then wait for the temperature as
 * described there. A module whose temperature we cannot read goes without it, and then every step
 * walks by time alone and nothing waits.
 * Refuses and returns the line of the offending step when a target lies above min(max_dc, p106), a
 * setpoint target below min_dc (a K201 threshold may be lower) or a step would last longer than
 * 2^32 ms; returns 0 when started. The planned time in the log leaves the waits out and takes the
 * step after a wait to start from the wait's temperature.
 */
uint16_t profile_start(struct profile_run *run, const struct profile *p, int16_t min_dc, int16_t max_dc,
                       int16_t start_dc, bool heating, uint32_t now_ms);

/*
 * Store the setpoint (0.1 C) for now_ms, or PROFILE_SETPOINT_OFF once over or while a K201 wait
 * lasts (the state is then PROFILE_RUNNING). measured_dc is the plate temperature now; the step
 * after a wait starts from it, at the tick the wait passes. Steps up to now_ms run in order, fan,
 * beep and LED steps included: afterwards run->fan_pct is the fan to apply, run->led the LED
 * colour and run->beeps the number of beeps to sound. Hardware is not touched here. now_ms must
 * not be earlier than the now_ms given to profile_start.
 *
 * A run that heats walks the setpoint by time just the same, but a step ends later than its planned
 * time when the plate lags behind, as Ukuetis handle_k203_tick and handle_k107_tick do: a ramp step
 * ends once its planned time has passed and the measured temperature has stayed within the
 * tolerance for the ramp settle (a drop below the tolerance starts that settle again, an overshoot
 * above does not), and a hold step waits for the hold settle within the tolerance before it starts
 * counting its time, that settle starting again on leaving the tolerance either way. A G-code line whose
 * first step begins with the plate more than the tolerance and 10.0 C above that step's target waits for
 * nothing: nothing heats the plate down, so its steps walk by time like a run without heating. The line
 * decides, not the step it was split into, so the hold of a cooling K107 goes by time like its jump,
 * while the hold of a heating one waits however far the ramp before it overshot.
 *
 * A waiting step gives up its planned time plus 300 s plus its settle after it began: the state is
 * PROFILE_TOO_SLOW, run->idx is the step, the setpoint is off and one beep is asked for. The 300 s
 * are the margin for reaching the target, by heating or by the slow cooling of the 10.0 C a line may
 * wait above it; a hold that has begun counting its time always finishes it. A K201 wait has no limit.
 */
enum profile_state profile_tick(struct profile_run *run, uint32_t now_ms, int16_t measured_dc, int16_t *setpoint_dc);

#endif
