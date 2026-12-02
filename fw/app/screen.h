/*
 * The screens of docs/UI.md 5, drawn through the primitives of lcd.c from one structure the application fills: the
 * application decides what the plate is doing and supplies the words, this puts them where docs/UI.md 2 says and
 * paints the chart of docs/UI.md 4. Nothing here reads hardware or a clock, so a screen drawn on this computer
 * (make screens, tools/screens/screens.c) is the screen the plate pushes to its panel.
 *
 * The whole screen is redrawn by one call: the plate redraws once a second, and the zones of docs/UI.md 2 tile the
 * glass, so every pixel is written and nothing of the screen before is left behind.
 */

#ifndef SCREEN_H
#define SCREEN_H

#include <stdbool.h>
#include <stdint.h>

/* Which screen of docs/UI.md 5 this is; it chooses what the field holds and what the four presses do (docs/UI.md 6). */
enum screen_id {
    SCREEN_LIST,                /* the list, which is home: manual heating, the programs of the disk, settings last */
    SCREEN_MANUAL,              /* manual heating: the setpoint while it stands, the chart while it heats */
    SCREEN_STEPS,               /* the steps of a program, standing or while it runs */
    SCREEN_RUN,                 /* a program running: the temperature of the plate and the chart */
    SCREEN_END,                 /* a run that finished or was stopped: the title says which */
    SCREEN_SETTINGS,            /* the settings, a row each, "name: value"; one of them may be open for editing */
    SCREEN_DISK,                /* the disk mode: the computer has the volume, the field holds the USB sign */
    SCREEN_PICK,                /* the choice before manual heating: the four presets, by hand, edit the presets */
    SCREEN_PRESETS,             /* the four presets, a row each, one of them may be open for editing */
};

#define SCREEN_CHART_COLS   128u /* one sample a pixel column of the chart (docs/UI.md 4) */
#define SCREEN_ROWS_SEEN    4u  /* rows of a list seen at once (docs/UI.md 2) */
#define SCREEN_ROW_CHARS    21u /* of a row of a list; longer text is cut at the edge of the field */
#define SCREEN_BAR_CHARS    26u /* of the title and the message together, the right part against the right edge */

/* The temperature above which the big number turns red (0.1 C, docs/UI.md 5). */
#define SCREEN_HOT_DC       500

/* A column of the plan where the program has nothing planned any more: that column of the dotted curve is empty. */
#define SCREEN_PLAN_NONE    INT16_MIN

/* One row of a list: a program of the disk, a step of a program, a setting, a preset, or the manual heating or settings row. */
struct screen_row {
    const char *text;           /* SCREEN_ROW_CHARS of it are seen */
    bool bad;                   /* a program that did not parse: drawn red, and red behind it when it is selected */
};

/*
 * The two curves of docs/UI.md 4 and the axis they are drawn against. Both arrays belong to the application: this
 * only reads them, so the run owns the memory and the sampling.
 *
 * The application's part, which docs/UI.md 4 fixes: seconds a column are chosen at the start (the planned time of
 * the run divided by 107, rounded up, at least 1; 5 s for manual heating), plan[] is filled once from the list of
 * steps so the whole program is visible from the first second, and one sample of the plate goes into the newest
 * column of fact[] as the run goes on. A program that eats the 21 reserve columns doubles seconds a column, thins
 * both arrays through every other sample and halves fact_n and fact_head; manual heating, which has no planned end,
 * lets the ring wrap instead and the chart scrolls. lo and hi are the temperature axis in whole degrees, chosen at
 * the start and left alone (manual heating raises hi once if the setpoint goes above it).
 */
struct screen_chart {
    const int16_t *plan;        /* SCREEN_CHART_COLS planned degrees, SCREEN_PLAN_NONE where nothing is; NULL: none */
    const int16_t *fact;        /* SCREEN_CHART_COLS measured degrees, a ring; a plate reaches 350, an adapter 400 */
    uint8_t fact_n;             /* columns of fact that hold a sample, up to SCREEN_CHART_COLS */
    uint8_t fact_head;          /* where the next sample goes: the oldest sample is fact_n columns behind it */
    int16_t lo, hi;             /* the bottom and the top of the temperature axis, whole degrees */
};

/*
 * One screen. The two bars take ready text because their wording is the application's decision (a fault of
 * regulator.h, a phase of profile.h, the summary of a program); the field is drawn from numbers, because where the
 * big temperature sits depends on how many digits it has.
 */
struct screen {
    enum screen_id id;

    /* What the buttons do here, on top of what the screen is (docs/UI.md 6). */
    bool running;               /* the plate is heating: no way back out of a run, and stop instead of start */
    bool can_start;             /* start is offered; it goes away when the application knows a start cannot work */
    bool editing;               /* SCREEN_SETTINGS, SCREEN_PRESETS: the selected value is open, and the two taps change it */
    bool action;                /* SCREEN_SETTINGS: the selected row does something instead of holding a value, so the
                                   hold starts it */

    /* The title bar: the name of the screen, and the module's name or "step 4 of 5" against the right edge. */
    const char *title;
    const char *title_right;    /* NULL for none */
    uint16_t title_color;       /* LCD_YELLOW; LCD_RED on a fault, LCD_GREEN on a run that is done */

    /* The message bar: what the plate is doing or what is wrong, and how long is left against the right edge. */
    const char *msg;
    const char *msg_right;      /* NULL for none */
    uint16_t msg_color;         /* LCD_WHITE; LCD_GREEN when it is there, LCD_RED on a fault */

    /* The big temperature (SCREEN_MANUAL, SCREEN_RUN, SCREEN_END). */
    bool plate_known;           /* false: dashes, because there is nothing to measure (no plate or tip, or a tip code that is no temperature) */
    int16_t plate_dc;           /* the plate now, 0.1 C */

    /* The watts beside it (SCREEN_MANUAL, SCREEN_RUN): what the plate takes now and what the input allows. */
    bool power_shown;           /* the two lines are drawn and the number stands in the rest of the field */
    uint16_t power_w;           /* the plate takes now, W; "45W" */
    bool power_from_usb;        /* the input is USB-C (the trident before the second line), else the DC socket (the plug) */
    uint16_t power_max_w;       /* the input allows, W, 0 on USB-C without a contract; "90W" */

    /* Under it: the chart when there is one, else the setpoint line of manual heating, "set to 100C". */
    const struct screen_chart *chart;   /* NULL: no run to draw */
    int16_t set_dc;                     /* where manual heating is told to go, 0.1 C */

    /* The rows (SCREEN_LIST, SCREEN_STEPS, SCREEN_SETTINGS, SCREEN_PICK, SCREEN_PRESETS): n_rows of them, the page from view, sel inverted. */
    const struct screen_row *rows;
    uint8_t n_rows;             /* all there are, not the ones seen: the scroll bar is drawn from it */
    uint8_t view;               /* the first row of the page */
    int8_t sel;                 /* the selected row, or the running step; -1 for none selected */
};

/* Draw the whole screen. Not from an interrupt: lcd.c shares one band buffer. */
void screen_draw(const struct screen *s);

#endif
