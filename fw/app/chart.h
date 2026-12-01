/*
 * The chart of a run (docs/UI.md 4) and the plan a profile is drawn against: the two arrays fw/app/screen.c paints,
 * the scales they are painted on, and what the steps of a profile plan to do. Nothing here reads hardware or a
 * clock: main.c says when a run begins, hands over one sample of the plate a second, and reads back what to draw.
 */

#ifndef CHART_H
#define CHART_H

#include <stdbool.h>
#include <stdint.h>

#include "profile.h"
#include "screen.h"

/*
 * What the steps of a profile plan: the sum of their planned times, the highest setpoint they ask for, how many
 * G-code lines they came from (a row of the steps screen each) and the two lines profile_start would refuse it on.
 * A run takes longer than total_ms whenever a heating step waits for the plate (fw/app/profile.h), so what the
 * screen calls the time left is a promise of no sooner.
 */
struct plan {
    uint32_t total_ms;
    int16_t peak_dc;                    /* 0.1 C, the highest target of the steps; 0 when none has one */
    uint8_t rows;                       /* G-code lines with a step on them, at most PROFILE_MAX_STEPS */
    uint16_t too_hot_line;              /* 0 when every step fits min_dc..max_dc */
    uint16_t too_long_line;             /* 0 when no step plans longer than a 32-bit count of milliseconds */
};

/* Walk the steps of p from start_dc and fill *out. Nothing is logged and no run is touched. */
void chart_plan_of(struct plan *out, const struct profile *p, int16_t start_dc, int16_t min_dc, int16_t max_dc);

/* The planned time of the run before step idx begins, ms. */
uint32_t chart_plan_until(const struct profile *p, int16_t start_dc, unsigned idx);

/*
 * Begin the chart of a run at now_ms with the plate at start_dc. A profile draws its whole plan from the first
 * second and takes its seconds a column from pl->total_ms; manual heating has no plan but the dotted line of its
 * setpoint, 5 s a column, and a ring that wraps instead of rescaling (docs/UI.md 4).
 */
void chart_start_profile(const struct profile *p, const struct plan *pl, int16_t start_dc, uint32_t now_ms);
void chart_start_manual(int16_t start_dc, int16_t set_dc, uint32_t now_ms);

/* One sample of the plate into the column this moment belongs to, when that column has none yet. */
void chart_sample(int16_t plate_dc, uint32_t now_ms);

/* Manual heating: the dotted line follows the setpoint, and the top of the axis rises if it goes above it. */
void chart_manual_set(int16_t set_dc);

/* What screen.h draws, or NULL before the first run since the boot. */
const struct screen_chart *chart_data(void);

/* For the log: the seconds a column the chart runs at now, and the columns that hold a sample. */
unsigned chart_seconds_a_column(void);
unsigned chart_filled(void);

#endif
