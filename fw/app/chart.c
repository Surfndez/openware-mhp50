/* The chart of a run and the plan of a profile, see chart.h. */

#include "chart.h"

#define RESERVE_COLS        (SCREEN_CHART_COLS / 6u)            /* columns docs/UI.md 4 leaves the plan spare */
#define PLAN_COLS           (SCREEN_CHART_COLS - RESERVE_COLS)  /* the plan of a profile is scaled to these */
#define MANUAL_SPC          5u                                  /* seconds a column of manual heating (docs/UI.md 4) */
#define MANUAL_HEADROOM     20                                  /* degrees of axis above the setpoint by hand */

static int16_t plan_row[SCREEN_CHART_COLS];
static int16_t fact_row[SCREEN_CHART_COLS];

static struct screen_chart data = { .plan = plan_row, .fact = fact_row };

static bool ready;              /* a run has set the chart up since the boot */
static bool has_plan;           /* a profile, whose columns may be halved; manual heating wraps its ring instead */
static unsigned spc = 1u;       /* seconds a column */
static uint32_t t0_ms;          /* when the run began */
static uint32_t taken;          /* samples put in: the columns of the run so far, counted past the width */

/* 0.1 C to whole degrees, to the nearest: the chart carries no tenths (docs/UI.md 2). */
static int16_t whole(int32_t dc)
{
    return (int16_t)(dc >= 0 ? (dc + 5) / 10 : -((-dc + 5) / 10));
}

/* Down and up to a multiple of ten, where docs/UI.md 4 puts the ends of the temperature axis. */
static int16_t floor10(int v)
{
    return (int16_t)(v >= 0 ? v - v % 10 : -(((-v) + 9) / 10) * 10);
}

static int16_t ceil10(int v)
{
    return (int16_t)(v >= 0 ? (v + 9) / 10 * 10 : -((-v) / 10) * 10);
}

/* The planned length of a step, clamped: profile_start refuses anything longer anyway. */
static uint32_t step_ms(const struct profile_step *s, int16_t from_dc)
{
    uint64_t ms = profile_step_ms(s, from_dc);

    return ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
}

void chart_plan_of(struct plan *out, const struct profile *p, int16_t start_dc, int16_t min_dc, int16_t max_dc)
{
    int16_t from = start_dc;
    int16_t hi = max_dc;
    uint64_t total = 0;

    if (p->p106_dc != 0 && p->p106_dc < hi) {
        hi = p->p106_dc;
    }
    out->peak_dc = 0;
    out->rows = 0;
    out->too_hot_line = 0;
    out->too_long_line = 0;
    for (unsigned i = 0; i < p->n_steps; i++) {
        const struct profile_step *s = &p->step[i];

        if (i == 0 || s->line != p->step[i - 1u].line) {
            out->rows++;
        }
        if (out->too_long_line == 0 && profile_step_ms(s, from) > UINT32_MAX) {
            out->too_long_line = s->line;       /* profile_start refuses this too (fw/app/profile.c) */
        }
        total += step_ms(s, from);
        if (profile_has_target(s->kind)) {
            /*
             * The bounds profile_start refuses a profile on (fw/app/profile.c), asked before the press so the list
             * can leave start out when this module cannot do the profile (docs/UI.md 5). A K201 threshold is the one
             * target that may lie below min_dc, because it drives no setpoint.
             */
            if (out->too_hot_line == 0
                && (s->target_dc > hi || (s->kind != PROFILE_WAIT && s->target_dc < min_dc))) {
                out->too_hot_line = s->line;
            }
            if (s->target_dc > out->peak_dc) {
                out->peak_dc = s->target_dc;
            }
            from = s->target_dc;
        }
    }
    out->total_ms = total > UINT32_MAX ? UINT32_MAX : (uint32_t)total;
}

uint32_t chart_plan_until(const struct profile *p, int16_t start_dc, unsigned idx)
{
    int16_t from = start_dc;
    uint64_t total = 0;

    for (unsigned i = 0; i < idx && i < p->n_steps; i++) {
        total += step_ms(&p->step[i], from);
        if (profile_has_target(p->step[i].kind)) {
            from = p->step[i].target_dc;
        }
    }
    return total > UINT32_MAX ? UINT32_MAX : (uint32_t)total;
}

/*
 * The setpoint the profile plans for t_ms into the run, in the whole degrees the chart is drawn in, or
 * SCREEN_PLAN_NONE once its planned time is over.
 */
static int16_t plan_at(const struct profile *p, int16_t start_dc, uint32_t t_ms)
{
    int16_t from = start_dc;
    uint32_t t0 = 0;

    for (unsigned i = 0; i < p->n_steps; i++) {
        const struct profile_step *s = &p->step[i];
        uint32_t d = step_ms(s, from);

        if (t_ms < t0 + d) {
            if (s->kind == PROFILE_RAMP_RATE || s->kind == PROFILE_RAMP_TIME) {
                return whole(from + (int32_t)(((int64_t)s->target_dc - from) * (t_ms - t0) / d));
            }
            return whole(s->target_dc);
        }
        t0 += d;
        if (profile_has_target(s->kind)) {
            from = s->target_dc;
        }
    }
    return t_ms <= t0 ? whole(from) : SCREEN_PLAN_NONE;  /* the last setpoint holds its own column, and no more */
}

/*
 * The start of a run: an empty ring, the seconds a column the caller worked out, and the bottom of the temperature
 * axis, which is 20 C or the plate now, whichever is lower, down to a ten (docs/UI.md 4). The top is the caller's,
 * because a profile takes it from the peak of its steps and manual heating from its setpoint.
 */
static void begin(int16_t start_dc, unsigned seconds_a_column, bool plan, uint32_t now_ms)
{
    int16_t start_c = whole(start_dc);

    spc = seconds_a_column != 0 ? seconds_a_column : 1u;
    has_plan = plan;
    t0_ms = now_ms;
    taken = 0;
    data.fact_n = 0;
    data.fact_head = 0;
    data.lo = floor10(start_c < 20 ? start_c : 20);
    data.hi = (int16_t)(data.lo + 10);
    ready = true;
}

/* The top of the axis, never below the bottom. */
static void set_top(int16_t top_c)
{
    data.hi = top_c > data.lo ? top_c : (int16_t)(data.lo + 10);
}

void chart_start_profile(const struct profile *p, const struct plan *pl, int16_t start_dc, uint32_t now_ms)
{
    uint32_t secs = (pl->total_ms + 999u) / 1000u;
    int16_t peak_c;

    begin(start_dc, (secs + PLAN_COLS - 1u) / PLAN_COLS, true, now_ms);
    /* The axis is drawn against the peak the steps ask for, or the plate itself when it starts hotter than that. */
    peak_c = whole(pl->peak_dc > start_dc ? pl->peak_dc : start_dc);
    set_top(ceil10(peak_c + (peak_c > data.lo ? (peak_c - data.lo) / 10 : 0)));
    for (unsigned i = 0; i < SCREEN_CHART_COLS; i++) {
        uint64_t t = (uint64_t)i * spc * 1000u;

        plan_row[i] = t > UINT32_MAX ? SCREEN_PLAN_NONE : plan_at(p, start_dc, (uint32_t)t);
    }
}

void chart_start_manual(int16_t start_dc, int16_t set_dc, uint32_t now_ms)
{
    begin(start_dc, MANUAL_SPC, false, now_ms);
    set_top((int16_t)(whole(set_dc) + MANUAL_HEADROOM));
    chart_manual_set(set_dc);
}

void chart_manual_set(int16_t set_dc)
{
    int16_t v = whole(set_dc);

    if (has_plan) {
        return;                                     /* a profile draws its own plan, and nothing moves it */
    }
    for (unsigned i = 0; i < SCREEN_CHART_COLS; i++) {
        plan_row[i] = v;
    }
    if (v > data.hi) {                              /* the setpoint went over the axis: raise the top (docs/UI.md 4) */
        data.hi = (int16_t)(v + MANUAL_HEADROOM);
    }
}

/* One sample into the column the head points at; the ring wraps, which is how manual heating scrolls. */
static void put(int16_t plate_dc)
{
    fact_row[data.fact_head] = whole(plate_dc);
    data.fact_head = (uint8_t)((data.fact_head + 1u) % SCREEN_CHART_COLS);
    if (data.fact_n < SCREEN_CHART_COLS) {
        data.fact_n++;
    }
    taken++;
}

/*
 * The rescale of docs/UI.md 4: a profile run that has eaten the reserve columns doubles the seconds a column and
 * thins both arrays through every other sample, so the whole plan stays in view. Only a chart filled to the width
 * without wrapping gets here, so fact_row holds its samples in order from index 0.
 */
static void thin(void)
{
    for (unsigned i = 0; i < SCREEN_CHART_COLS / 2u; i++) {
        fact_row[i] = fact_row[2u * i];
        plan_row[i] = plan_row[2u * i];
    }
    for (unsigned i = SCREEN_CHART_COLS / 2u; i < SCREEN_CHART_COLS; i++) {
        plan_row[i] = SCREEN_PLAN_NONE;             /* the plan ended well inside the half that is left */
    }
    data.fact_n = data.fact_head = SCREEN_CHART_COLS / 2u;
    taken = SCREEN_CHART_COLS / 2u;
    spc *= 2u;
}

void chart_sample(int16_t plate_dc, uint32_t now_ms)
{
    if (!ready) {
        return;
    }
    for (unsigned guard = 0; guard < SCREEN_CHART_COLS; guard++) {
        uint32_t col = (now_ms - t0_ms) / (spc * 1000u);

        if (taken > col) {
            return;                                 /* this column has its sample already */
        }
        if (has_plan && taken == SCREEN_CHART_COLS) {
            thin();
            continue;                               /* the column this moment belongs to has moved */
        }
        put(plate_dc);
    }
}

const struct screen_chart *chart_data(void)
{
    return ready ? &data : 0;
}

unsigned chart_seconds_a_column(void)
{
    return spc;
}

unsigned chart_filled(void)
{
    return data.fact_n;
}
