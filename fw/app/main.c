/*
 * Application for the Miniware MHP50. The loader (fw/loader/) starts it at 0x08012000. It chooses the power input once
 * (heater.c), starts the screen, the fan, the LED and the two buttons, and once a second reads the module in the
 * socket and the sensors. This file is the interface of docs/UI.md: it keeps which screen is open, fills the structure
 * of screen.h and hands it to screen.c, which paints it.
 *
 * The list is home (docs/UI.md 6): its first row is manual heating, the .gcode files of the disk follow. A tap moves
 * the selection, a hold of the left button opens the steps of a program and a hold of the right button starts it; on
 * the manual heating row the right hold opens the choice of a preset, "Set by hand" or the editing of the presets.
 * Manual heating takes its setpoint from a preset, or from the two taps, 5 C each;
 * a program runs from the chart screen, whose left tap shows its steps and whose left hold comes back. A hold of the
 * right button stops a run, and the end of one, by hand, by a protection or because a step was too slow, leaves the
 * screen of docs/UI.md 5 that says so until a tap takes it away. The chart of both kinds of run lives in chart.c.
 *
 * The profile runner (profile.c) walks the setpoint by time, keeps a heating step going until the plate has reached
 * it, and asks for the fan, the LED and the beeps of the profile's M200, M150 and K150, which this file applies; a
 * step that has not reached its target by its limit stops the run with "Step N was too slow".
 *
 * A plate heats in both modes through the stock's regulator (regulator.c) and heater (heater.c): to the constant
 * temperature with the boost of the stock's Heat, or to the profile's setpoint without it, off during a K201 wait.
 * A soldering iron adapter heats to the constant temperature only, by the regulator of its own, to 400 C; a program
 * does not start on it. A start is not offered at all when the screen already knows it cannot work -- nothing in the
 * socket, a tip that does not read, the USB-C input, VIN below 8 V, a program that did not parse or asks for more than
 * this plate can do or is selected with an adapter in the socket -- and the reason stands in the message bar instead.
 * The two refusals found only in the moment of the start, the tilt sensor and the heater resistance measured in idle,
 * come back as a red message. The stock's protections stop the run and give it the screen of docs/UI.md 5: no plate
 * (the thermocouple open, or R outside 2.00-7.00 ohm), the plate tilted, the module body above 80 C, VIN below 8 V
 * twice or below 4.5 V once; so do a module lost or changed and a tilt sensor that stops answering. An adapter has the
 * same for the tip: R outside 2.00-7.00 ohm in one measurement of the run, PC5 open twice running, and, ours, a PC5 so
 * high that the reading no longer rises with the heat. The stock's TIME OVER is left out by the owner's choice: constant temperature heats
 * until it is stopped (docs/SPEC.md 1). A stop, the end of a profile or a fault turns the heater off at once.
 *
 * The screen goes into the text log in the noinit RAM ring as one line whenever it changes, the regulator a line
 * every period: that log, and MEASure? of the command channel, are how a computer sees what is on the glass. The same
 * text goes onto the plate's own disk as the run writes it, in RUNLOG.TXT (runlog.c), so the log of the last run is
 * there for a computer to read; the file holds that run and nothing of the one before it.
 * On USB the application is a serial port and a disk (usb.c, msc.c). The port, and Bluetooth (ble.c), carry the
 * command channel of scpi.h, whose commands reach this file through ui.h: what the plate is doing, and the starts,
 * the stop and the settings, which go the ways the buttons go. Whatever faults ends in fault.c, which resets into the
 * loader.
 *
 * The volume has one owner at a time. By default it is the plate: the host sees no medium (msc.c), and the firmware
 * reads the volume (disk.c), listing the G-code files at the start and again once something has written to it, and
 * writes it with the heater off - the room for the run's log, and the files the command channel writes or deletes.
 * The owner hands the volume to the host by entering the disk mode from the settings; while the mode is on the plate
 * does not touch the volume and the channel's commands on it are refused, as its writes are while a run goes, and
 * leaving the mode reads the volume again. USB runs in its interrupt; what needs SPI1 (the W25Q64 reads and writes)
 * waits for the main loop and board_idle().
 *
 * Nothing here touches PC0-PC2.
 */

#include "adc.h"
#include "ble.h"
#include "board.h"
#include "buttons.h"
#include "chart.h"
#include "disk.h"
#include "fan.h"
#include "heater.h"
#include "lcd.h"
#include "led.h"
#include "log.h"
#include "mhp50.h"
#include "module.h"
#include "msc.h"
#include "pd.h"
#include "profile.h"
#include "regulator.h"
#include "runlog.h"
#include "scpi.h"
#include "screen.h"
#include "settings.h"
#include "tilt.h"
#include "ui.h"
#include "usb.h"
#include "spi.h"

#define REPORT_PERIOD_MS    1000u
#define SENSOR_LOG_MS       10000u          /* the raw sensor line goes into the log this often */
#define DISK_SETTLE_MS      1000u           /* no block written for this long: the host is done, the disk is read again */
#define BAR_LEN             48u             /* a title or a message: 26 characters are seen, the rest is cut */
#define ROW_LEN             32u             /* a row of a list: SCREEN_ROW_CHARS of it are seen, the rest is cut */
#define BUTTON_ALL          (BUTTON_A_SHORT | BUTTON_A_LONG | BUTTON_B_SHORT | BUTTON_B_LONG)

/* The setpoint after the start, its step, and the limits (docs/mhp50.md 5), in 0.1 C. */
#define HOLD_START_DC       1000
#define HOLD_STEP_DC        50
#define MIN_DC              500
#define PLATE_MAX_DC        3500
#define ADAPTER_MAX_DC      4000

/* How near the setpoint manual heating calls itself there, 0.1 C: the tolerance a profile has by default. */
#define MANUAL_TOL_DC       20

static volatile uint32_t ticks_ms;

void SysTick_Handler(void)
{
    ticks_ms++;
    heater_tick_1ms();
    buttons_tick(ticks_ms);
}

void USB_LP_CAN1_RX0_IRQHandler(void)
{
    usb_poll();
}

const struct usb_config usb_config = {
    .mode = MODE_APP,
    .config_descr = msc_config_descr,
    .configured = msc_configured,
    .class_request = msc_class_request,
    .transfer_done = msc_transfer_done,
    .halt_cleared = msc_halt_cleared,
};

static char *put_str(char *p, const char *s)
{
    while (*s != '\0') {
        *p++ = *s++;
    }
    *p = '\0';
    return p;
}

/* v in decimal. */
static char *put_int(char *p, int32_t v)
{
    char digits[12];
    unsigned n = 0;
    uint32_t u = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;

    do {
        digits[n++] = (char)('0' + u % 10u);
        u /= 10u;
    } while (u != 0);
    if (v < 0) {
        digits[n++] = '-';
    }
    while (n != 0) {
        *p++ = digits[--n];
    }
    *p = '\0';
    return p;
}

/* A name as text, at most max characters: what is not printable ASCII shows as '?'. */
static char *put_name(char *p, const char *name, unsigned max)
{
    for (; *name != '\0' && max != 0; name++, max--) {
        *p++ = *name >= ' ' && *name <= '~' ? *name : '?';
    }
    *p = '\0';
    return p;
}

/* v in whole degrees, from 0.1 C, to the nearest: the screen carries no tenths (docs/UI.md 2). */
static char *put_whole_c(char *p, int32_t dc)
{
    p = put_int(p, dc >= 0 ? (dc + 5) / 10 : -((-dc + 5) / 10));
    *p++ = 'C';
    *p = '\0';
    return p;
}

/* Whole seconds as m:ss, the minutes without a leading zero: the time of a step, "stops 1:35" (docs/UI.md 5). */
static char *put_mmss(char *p, uint32_t s)
{
    p = put_int(p, (int32_t)(s / 60u));
    *p++ = ':';
    *p++ = (char)('0' + s % 60u / 10u);
    *p++ = (char)('0' + s % 10u);
    *p = '\0';
    return p;
}

/* A span of time as the bars write it: seconds up to 100 seconds, minutes beyond that (docs/UI.md 5). */
static char *put_span(char *p, uint32_t s)
{
    if (s < 100u) {
        return put_str(put_int(p, (int32_t)s), " s");
    }
    return put_str(put_int(p, (int32_t)((s + 30u) / 60u)), " min");
}

enum ui_mode { UI_HOLD, UI_PROFILE };
enum ui_state { UI_IDLE, UI_RUNNING };

/* Which screen of docs/UI.md 5 is open is enum screen_id of screen.h: the list is home and the screen of the first
 * second (docs/UI.md 6). */

/* What the last read_sensors() read. */
static struct {
    struct module m;
    int32_t temp_dc;                        /* 0.1 C, the plate's or the adapter tip's; meaningful with temp_known */
    bool temp_known;                        /* a plate, or an adapter whose tip reading is a temperature */
    enum tip_state tip;                     /* an adapter: why the tip reading is not, when it is not */
    int32_t ntc_dc;
    int32_t mcu_c;
    uint16_t pa2, pa3, pc3, pc5, pb0;
    unsigned source;
    uint32_t vin_mv;
} sensed;

static enum ui_mode mode = UI_HOLD;         /* of the run going, or of the last one */
static enum ui_state state = UI_IDLE;
static enum screen_id screen_now = SCREEN_LIST;
static int16_t hold_dc = HOLD_START_DC;
static uint32_t pd_mv_seen, pd_ma_seen;     /* the contract the duty limit was worked out for */

/* The list of docs/UI.md 5: row 0 is manual heating, the files of the disk follow and the settings come last, so
 * there are always two rows. */
#define LIST_ROWS           (2u + DISK_MAX_FILES)
#define NO_FILE             LIST_ROWS           /* prof holds no file of the list */
static uint8_t sel_row;                     /* the row the list has selected */
static uint8_t list_view;                   /* the first row of the list's page */
static uint8_t steps_view;                  /* the first row of the steps page */
static uint8_t settings_sel;                /* the setting the settings screen has selected */
static uint8_t settings_view;               /* the first row of the settings page */
static bool settings_editing;               /* its value is open: the taps change it; the presets screen uses it too */
static int16_t settings_was;                /* what it held when it was opened: the left hold puts it back */
static uint8_t pick_sel;                    /* the row of the choice before manual heating that is selected */
static uint8_t pick_view;                   /* the first row of its page */
static uint8_t presets_sel;                 /* the preset the presets screen has selected */
static uint8_t presets_view;                /* the first row of its page */
static uint8_t followed_row = 0xFFu;        /* the row the steps page last moved to show: a tap may scroll away */

static struct profile prof;                 /* the profile of the selected row, or of the run going */
static unsigned prof_file = NO_FILE;        /* which file of the list is parsed into prof */
static struct plan prof_plan;               /* what the steps of prof plan: chart.h */
static struct profile_run run;
static int16_t setpoint_dc;                 /* of the run; PROFILE_SETPOINT_OFF during a K201 wait */
static struct module run_module;            /* the module the run began with */
static uint32_t run_start_ms;
static int16_t run_start_dc;                /* the plate when the run began: the plan is laid out from it */
static uint32_t run_s;                      /* seconds of the finished run */
static char notice[BAR_LEN];                /* a start refused: red on the screen it was refused on, until the next try */
static char last_fault[BAR_LEN];            /* how the last run ended badly: red on the manual screen, until the next start */
static char run_name[PROFILE_NAME_LEN];     /* the name of the profile that runs or has run */
static char run_file[DISK_NAME_LEN + 1u];   /* the file of the program that runs or has run, "" for manual heating */
static uint8_t fan_applied;
static uint8_t led_applied[3];

/* The screen of docs/UI.md 5 that a run leaves behind: what happened, what to do about it, and its colour. */
static char end_title[BAR_LEN];
static char end_msg[BAR_LEN];
static uint16_t end_color = LCD_RED;

/* The rows of the two lists, and the text of the step rows: a row for every G-code line that carries a step. */
static struct screen_row list_rows[LIST_ROWS];
static struct screen_row step_rows[PROFILE_MAX_STEPS];
/* The settings screen: a row for each setting, and after them the entry of the disk mode, which has no value. */
#define SETTINGS_ROWS       (SETTING_SHOWN + 1u)
#define DISK_ROW            SETTING_SHOWN
static struct screen_row settings_rows[SETTINGS_ROWS];
static char settings_text[SETTINGS_ROWS][SCREEN_ROW_CHARS + 1u];
/* The choice before manual heating: the presets, then "Set by hand" and "Edit presets"; the presets screen holds
 * the presets alone. A preset row reads "215C", as the manual screen writes its setpoint. */
#define PRESETS             (SETTING_COUNT - SETTING_PRESET_1)
#define PICK_ROWS           (PRESETS + 2u)
#define PICK_HAND_ROW       PRESETS
#define PICK_EDIT_ROW       (PRESETS + 1u)
static struct screen_row pick_rows[PICK_ROWS];
static char preset_text[PRESETS][8];
static char step_text[PROFILE_MAX_STEPS][ROW_LEN];
static uint8_t row_of_step[PROFILE_MAX_STEPS];
static uint8_t n_step_rows;

/* The bars of the screen being built, the same bars of the last screen built as the glass shows them (the title with
 * its right part, the message and its right part apart), and the last screen logged. */
static char bar_title[BAR_LEN], bar_title_right[BAR_LEN], bar_msg[BAR_LEN], bar_msg_right[BAR_LEN];
static char shown_title[SCREEN_BAR_CHARS + 1u], shown_msg[SCREEN_BAR_CHARS + 1u];
static char shown_msg_right[SCREEN_BAR_CHARS + 1u];
static char logged[256];

/* A command of the channel changed what the glass shows without changing the screen or the run: redraw this pass. */
static bool redraw_asked;

static bool module_same(const struct module *a, const struct module *b)
{
    if (a->cls != b->cls || a->subtype != b->subtype || a->name_valid != b->name_valid) {
        return false;
    }
    for (unsigned i = 0; a->name_valid && i <= MODULE_NAME_LEN; i++) {
        if (a->name[i] != b->name[i]) {
            return false;
        }
        if (a->name[i] == '\0') {
            break;
        }
    }
    return true;
}

static int16_t max_dc(void)
{
    return sensed.m.cls == MODULE_PLATE || sensed.m.cls == MODULE_NONE ? PLATE_MAX_DC : ADAPTER_MAX_DC;
}

static void clamp_hold(void)
{
    hold_dc = hold_dc < MIN_DC ? MIN_DC : hold_dc > max_dc() ? max_dc() : hold_dc;
}

/* The plate or tip temperature for the profile runner; 0 with nothing to read. */
static int16_t measured_dc(void)
{
    return sensed.temp_known ? (int16_t)sensed.temp_dc : 0;
}

static bool profile_running(void)
{
    return state == UI_RUNNING && mode == UI_PROFILE;
}

/* Whether the disk mode is open: the computer owns the volume, so the plate reads and writes none of it. */
static bool disk_mode(void)
{
    return screen_now == SCREEN_DISK;
}

/* How many rows the list has: manual heating, the files of the disk, then the settings (docs/UI.md 5). */
static unsigned list_count(void)
{
    return 2u + disk_count();
}

/* Whether the last row, the settings, is the one selected. */
static bool sel_settings(void)
{
    return sel_row == list_count() - 1u;
}

/* The file of the disk the selected row stands for, or NULL when manual heating or the settings are selected. */
static const struct disk_file *sel_file(void)
{
    return sel_row != 0 && !sel_settings() ? disk_file(sel_row - 1u) : 0;
}

/* The name of a program as a bar shows it: the P001 name, or the file's own when it has none. */
static const char *file_title(const struct disk_file *f)
{
    return f->title[0] != '\0' ? f->title : f->name;
}

/*
 * The rows of the steps screen (docs/UI.md 5): one for every G-code line of prof that carries a step, in words, and
 * row_of_step[] to find the row of the step that runs. A K107 is a jump and a hold of the same line, and the hold is
 * what the row says; start_dc is the temperature the first step plans from, which decides "up to" against "cool".
 */
static void build_step_rows(int16_t start_dc)
{
    int16_t from = start_dc;

    n_step_rows = 0;
    for (unsigned i = 0; i < prof.n_steps && i < PROFILE_MAX_STEPS; i++) {
        const struct profile_step *s = &prof.step[i];
        bool first = i == 0 || s->line != prof.step[i - 1u].line;
        uint64_t ms = profile_step_ms(s, from);
        uint32_t secs = ms / 1000u > UINT32_MAX ? UINT32_MAX : (uint32_t)(ms / 1000u);

        if (first) {
            n_step_rows++;
        }
        row_of_step[i] = (uint8_t)(n_step_rows - 1u);
        if (first || s->kind == PROFILE_HOLD) {
            char *p = step_text[n_step_rows - 1u];

            switch (s->kind) {
            case PROFILE_HOLD:
                p = put_whole_c(put_str(p, "hold "), s->target_dc);
                put_mmss(put_str(p, " "), secs);
                break;
            case PROFILE_WAIT:
                put_whole_c(put_str(p, "cool to "), s->target_dc);
                break;
            case PROFILE_FAN:
                put_str(put_int(put_str(p, "fan "), (int32_t)s->arg), "%");
                break;
            case PROFILE_BEEP:
                put_str(p, "beep");
                break;
            case PROFILE_LED:
                put_str(p, "light");
                break;
            default:                                    /* a ramp, by rate or by time, and the jump of a K203 R0 */
                p = put_str(p, s->target_dc >= from ? "up to " : "cool ");
                p = put_whole_c(p, s->target_dc);
                put_mmss(put_str(p, " "), secs);
                break;
            }
            step_rows[n_step_rows - 1u].text = step_text[n_step_rows - 1u];
            step_rows[n_step_rows - 1u].bad = false;
        }
        if (profile_has_target(s->kind)) {
            from = s->target_dc;
        }
    }
}

/* The row of the steps screen the running step is on, from 0: the title's "4/5" counts these. */
static unsigned step_row(void)
{
    return run.idx < PROFILE_MAX_STEPS ? row_of_step[run.idx] : 0;
}

/*
 * prof holds a profile to show or to start: the one of the selected row while nothing heats, with prof_plan worked
 * out for the module in the socket, or the one of the run going, which owns prof and prof_plan from its start.
 * False when there is no profile: no file selected, or one that does not parse.
 */
static bool profile_ready(void)
{
    if (state == UI_RUNNING) {
        if (mode != UI_PROFILE) {
            return false;
        }
        build_step_rows(run_start_dc);
        return true;
    }
    if (sel_file() == 0 || !sel_file()->valid) {
        prof_file = NO_FILE;
        n_step_rows = 0;
        return false;
    }
    if (prof_file != sel_row - 1u) {
        prof_file = NO_FILE;
        n_step_rows = 0;
        if (!disk_load(sel_row - 1u, &prof)) {
            return false;
        }
        prof_file = sel_row - 1u;
    }
    chart_plan_of(&prof_plan, &prof, measured_dc(), MIN_DC, max_dc());
    build_step_rows(measured_dc());
    return true;
}

/* Why no start can work, in the words of docs/UI.md 5, or NULL: known without a press, so start is not offered. */
static const char *start_block(void)
{
    if (sensed.m.cls == MODULE_NONE) {
        return "Put a plate on to start";
    }
    if (sensed.m.cls >= MODULE_SA80 && sensed.tip != TIP_OK) {
        if (sensed.tip == TIP_ABOVE_PEAK) {
            return "Tip is too hot to read";
        }
        return sensed.tip == TIP_SHORT ? "Tip sensor is shorted" : "Tip sensor is open";
    }
    if (!heater_input_can_heat()) {                 /* USB-C without a PD contract of 8 V or more */
        return "USB power cannot heat";
    }
    if (sensed.vin_mv < REGULATOR_VIN_MIN_MV) {
        return "Power too low to heat";
    }
    return 0;
}

/* The same for the program of the selected row: it did not parse, or a step asks for more than this plate can do. */
static const char *program_block(void)
{
    static char text[BAR_LEN];
    const struct disk_file *f = sel_file();

    if (f == 0) {
        return 0;
    }
    if (sensed.m.cls >= MODULE_SA80) {
        return "Programs need a plate";
    }
    if (!f->valid || prof_file != sel_row - 1u) {
        char *p = put_str(text, "Bad program");

        if (f->err_line != 0) {
            put_int(put_str(p, ", line "), (int32_t)f->err_line);
        }
        return text;
    }
    if (prof_plan.too_hot_line != 0) {
        put_str(put_int(put_str(text, "Line "), (int32_t)prof_plan.too_hot_line), " asks too much heat");
        return text;
    }
    if (prof_plan.too_long_line != 0) {         /* the other refusal of profile_start (fw/app/profile.c) */
        put_str(put_int(put_str(text, "Line "), (int32_t)prof_plan.too_long_line), " takes too long");
        return text;
    }
    return 0;
}

/*
 * Whether the screen offers start for what is selected now: docs/UI.md 5 takes the start icon away rather than
 * refuse the press. prof_ok is what profile_ready() said this pass, so nothing reads a plan older than it.
 */
static bool can_start(bool prof_ok)
{
    if (start_block() != 0) {
        return false;
    }
    if (screen_now == SCREEN_MANUAL) {
        return true;
    }
    if (screen_now == SCREEN_PICK) {            /* "Set by hand" and "Edit presets" open a screen, they do not heat */
        return pick_sel < PRESETS;
    }
    return prof_ok && program_block() == 0;
}

/* Why a start was refused in the moment of the press, as docs/UI.md 5 words it, by enum regulator_fault. */
static const char *const refusal_text[] = {
    [REGULATOR_OK] = "", [REGULATOR_NO_PLATE] = "No plate contact", [REGULATOR_OVER_TURN] = "Tipped over",
    [REGULATOR_BODY_HOT] = "Too hot inside", [REGULATOR_LOW_VOLTAGE] = "Power too low to heat",
    [REGULATOR_NO_TILT] = "Tilt sensor is dead", [REGULATOR_NO_TIP] = "No tip contact",
    [REGULATOR_TIP_OPEN] = "Tip sensor is open", [REGULATOR_TIP_PEAK] = "Tip is too hot to read",
};

/* The screen a protection leaves (docs/UI.md 5): what happened, and what to do about it; NULL asks for "Ran 3 min". */
static const struct {
    const char *title;
    const char *advice;
} fault_screen[] = {
    [REGULATOR_OK] = { "Stopped", 0 },
    [REGULATOR_NO_PLATE] = { "Lost the plate", "Check it is seated" },
    [REGULATOR_OVER_TURN] = { "Tipped over", "Put it flat and try again" },
    [REGULATOR_BODY_HOT] = { "Too hot inside", "Let it cool down" },
    [REGULATOR_LOW_VOLTAGE] = { "Power dropped", "Check the power supply" },
    [REGULATOR_NO_TILT] = { "Tilt sensor went quiet", 0 },
    [REGULATOR_NO_TIP] = { "Lost the tip", "Check it is seated" },
    [REGULATOR_TIP_OPEN] = { "Tip sensor went quiet", "Check it is seated" },
    [REGULATOR_TIP_PEAK] = { "Tip too hot to read", "Let it cool down" },
};

/* Beeps the main loop is to sound, on top of the ones the profile asks for. */
static uint8_t beeps_wanted;

/*
 * The run is over, and the screen of docs/UI.md 5 says how: the heater off, the run's log file closed, and the title
 * and message the end screen keeps until a tap takes it away. advice NULL asks for "Ran 3 min"; a run that ended
 * badly also leaves its cause on the screen of manual heating, until the next start (docs/UI.md 5), which a stop by
 * the owner's own hand does not.
 */
static void end_run(const char *title, const char *advice, uint16_t color, bool fault)
{
    run_s = (ticks_ms - run_start_ms) / 1000u;
    regulator_stop();
    state = UI_IDLE;
    screen_now = SCREEN_END;
    end_color = color;
    put_name(end_title, title, sizeof end_title - 1u);
    if (advice != 0) {
        put_name(end_msg, advice, sizeof end_msg - 1u);
    } else {
        put_span(put_str(end_msg, "Ran "), run_s);
    }
    notice[0] = '\0';
    last_fault[0] = '\0';
    if (fault) {
        put_name(last_fault, title, sizeof last_fault - 1u);
    }
    log_printf("run over: %s / %s\n", end_title, end_msg);
    runlog_end();
}

/* A protection, a module gone or an accelerometer that went quiet: one beep and the red screen of docs/UI.md 5. */
static void fault_run(const char *title, const char *advice)
{
    beeps_wanted++;
    end_run(title, advice, LCD_RED, true);
}

/*
 * Start a run of this kind: manual heating to hold_dc, or the program of the selected row. NULL when it started;
 * else the words of docs/UI.md 5 for why not, which also stand in red on the screen it was refused on until the
 * next attempt.
 */
static const char *start_run(enum ui_mode want)
{
    uint32_t now = ticks_ms;
    uint32_t log_from = noinit.log.head;    /* the run's file holds the log from here on, the start itself included */
    enum regulator_fault refusal;
    const char *block = start_block();

    notice[0] = '\0';                       /* the red line of docs/UI.md 5 stands until this, the next attempt */
    last_fault[0] = '\0';
    if (block != 0) {
        put_name(notice, block, sizeof notice - 1u);
        return notice;
    }
    if (want == UI_PROFILE) {
        unsigned line;

        if (!profile_ready() || (block = program_block()) != 0) {
            put_name(notice, block != 0 ? block : "Bad program", sizeof notice - 1u);
            return notice;
        }
        /* The runner waits for the temperature of a plate; a module whose temperature we cannot read yet
         * would walk the profile by time. Only a plate reaches this line, the rest is refused above. */
        line = profile_start(&run, &prof, MIN_DC, max_dc(), measured_dc(), sensed.m.cls == MODULE_PLATE, now);
        if (line != 0) {
            put_str(put_int(put_str(notice, "Line "), (int32_t)line), " asks too much heat");
            return notice;
        }
        setpoint_dc = PROFILE_SETPOINT_OFF;
        put_name(run_name, prof.name[0] != '\0' ? prof.name : sel_file()->name, sizeof run_name - 1u);
    }
    /* The last checks, before the heater is armed: an input that can heat at 8 V or more, the tilt sensor (a plate's),
     * R. */
    refusal = regulator_start(&sensed.m, now);
    if (refusal != REGULATOR_OK) {
        put_name(notice, refusal_text[refusal], sizeof notice - 1u);
        return notice;
    }
    put_str(run_file, want == UI_PROFILE ? sel_file()->name : "");
    mode = want;
    run_module = sensed.m;
    run_start_ms = now;
    run_start_dc = measured_dc();
    state = UI_RUNNING;
    screen_now = want == UI_HOLD ? SCREEN_MANUAL : SCREEN_RUN;
    steps_view = 0;
    followed_row = 0xFFu;
    if (want == UI_HOLD) {
        chart_start_manual(run_start_dc, hold_dc, now);
    } else {
        chart_plan_of(&prof_plan, &prof, run_start_dc, MIN_DC, max_dc());
        chart_start_profile(&prof, &prof_plan, run_start_dc, now);
        build_step_rows(run_start_dc);
    }
    /* The heater is armed but off until the first regulator_tick() below in the loop, so the FatFs writes that make
     * room for the run's log still happen with nothing heating. */
    runlog_begin(log_from);
    log_printf("run started\n");
    return 0;
}

/* Open a screen; the red line of a refusal belongs to the screen it was refused on. */
static void go(enum screen_id to)
{
    if (to != screen_now) {
        notice[0] = '\0';
    }
    screen_now = to;
    if (to == SCREEN_STEPS) {
        steps_view = 0;
        followed_row = 0xFFu;               /* the page is to find the running step again, wherever it has got to */
    }
}

/* The page of a list follows its selection: SCREEN_ROWS_SEEN rows are on the glass at once. */
static uint8_t page_of(uint8_t view, uint8_t at, unsigned n)
{
    unsigned last = n > SCREEN_ROWS_SEEN ? n - SCREEN_ROWS_SEEN : 0;

    if (view > last) {
        view = (uint8_t)last;
    }
    if (at < view) {
        return at;
    }
    if (at >= view + SCREEN_ROWS_SEEN) {
        return (uint8_t)(at - (SCREEN_ROWS_SEEN - 1u));
    }
    return view;
}

/* A list is a ring: off the last row a tap lands on the first, and off the first on the last. */
static void move_sel(uint8_t *sel, uint8_t *view, unsigned count, int step)
{
    int n = (int)count;
    int at = (int)*sel + step;

    *sel = (uint8_t)(at < 0 ? n - 1 : at >= n ? 0 : at);
    *view = page_of(*view, *sel, count);
}

/* The steps screen has no cursor of its own: a tap scrolls its page (docs/UI.md 5). */
static void scroll_steps(int step)
{
    int at = (int)steps_view + step;
    int last = n_step_rows > SCREEN_ROWS_SEEN ? (int)n_step_rows - (int)SCREEN_ROWS_SEEN : 0;

    steps_view = (uint8_t)(at < 0 ? 0 : at > last ? last : at);
}

static void set_hold(int step)
{
    hold_dc = (int16_t)(hold_dc + step);
    clamp_hold();
    if (state == UI_RUNNING && mode == UI_HOLD) {
        chart_manual_set(hold_dc);
    }
}

/* The row of a setting as the screen shows it: "name: value". */
static void settings_row(uint8_t i)
{
    settings_value(i, put_str(put_str(settings_text[i], settings_name(i)), ": "));
    settings_rows[i].text = settings_text[i];
    settings_rows[i].bad = false;
}

/* The entry of the disk mode, the row after the settings. */
static void settings_disk_row(void)
{
    put_str(settings_text[DISK_ROW], "USB disk");
    settings_rows[DISK_ROW].text = settings_text[DISK_ROW];
    settings_rows[DISK_ROW].bad = false;
}

/* The rows of the two preset screens: each preset as "215C". */
static void preset_rows(void)
{
    for (uint8_t i = 0; i < PRESETS; i++) {
        put_whole_c(preset_text[i], settings_get((uint8_t)(SETTING_PRESET_1 + i)));
        pick_rows[i].text = preset_text[i];
        pick_rows[i].bad = false;
    }
    pick_rows[PICK_HAND_ROW].text = "Set by hand";
    pick_rows[PICK_EDIT_ROW].text = "Edit presets";
}

/* A tap of the editing: the value a step down or up, applied at once by settings_set(). */
static void settings_change(int dir)
{
    settings_set(settings_sel, (int16_t)(settings_get(settings_sel) + dir * settings_step(settings_sel)));
    settings_row(settings_sel);
}

/* A tap of the editing of a preset: a step down or up, applied at once like a setting. */
static void preset_change(int dir)
{
    uint8_t s = (uint8_t)(SETTING_PRESET_1 + presets_sel);

    settings_set(s, (int16_t)(settings_get(s) + dir * settings_step(s)));
}

/* Opening the selected row of the list: the steps of a program (the left hold), or what the two other rows are for
 * (the right hold): the choice before manual heating, and the settings. */
static void open_row(void)
{
    if (sel_row == 0) {
        go(SCREEN_PICK);
    } else if (sel_settings()) {
        for (uint8_t i = 0; i < SETTING_SHOWN; i++) {
            settings_row(i);
        }
        settings_disk_row();
        go(SCREEN_SETTINGS);
    } else if (profile_ready()) {
        go(SCREEN_STEPS);
    }
}

/* One button event on the screen that is open: the table of docs/UI.md 6 and nothing besides it. */
static void press(uint8_t event)
{
    bool running = state == UI_RUNNING;

    switch (screen_now) {
    case SCREEN_LIST:
        switch (event) {
        case BUTTON_A_SHORT: move_sel(&sel_row, &list_view, list_count(), -1); break;
        case BUTTON_B_SHORT: move_sel(&sel_row, &list_view, list_count(), 1); break;
        case BUTTON_A_LONG:
            if (sel_row != 0 && !sel_settings()) {      /* manual heating and the settings are opened by the right hold */
                open_row();
            }
            break;
        case BUTTON_B_LONG:
            /*
             * The right hold is what does the thing the selected row is for: it starts a program, it opens the choice
             * of how much manual heating heats to, and it opens the settings, the way it opens the value of a
             * settings row. Nothing starts from those two rows.
             */
            if (sel_row == 0 || sel_settings()) {
                open_row();
            } else {
                start_run(UI_PROFILE);
            }
            break;
        default:             break;
        }
        break;
    case SCREEN_SETTINGS:
        switch (event) {
        case BUTTON_A_SHORT:
            if (settings_editing) {
                settings_change(-1);
            } else {
                move_sel(&settings_sel, &settings_view, SETTINGS_ROWS, -1);
            }
            break;
        case BUTTON_B_SHORT:
            if (settings_editing) {
                settings_change(1);
            } else {
                move_sel(&settings_sel, &settings_view, SETTINGS_ROWS, 1);
            }
            break;
        case BUTTON_A_LONG:
            /*
             * Back is one level and it keeps nothing: the value goes back to what the row held when it was opened,
             * applied as every change is, and the flash page is not written. Only the right hold keeps a value.
             */
            if (settings_editing) {
                settings_set(settings_sel, settings_was);
                settings_row(settings_sel);             /* the row shows the value: it goes back with it */
                settings_editing = false;
            } else {
                go(SCREEN_LIST);
            }
            break;
        case BUTTON_B_LONG:                             /* editing: keep it; else open the value or the disk */
            if (settings_editing) {
                settings_editing = false;
                settings_save();
            } else if (settings_sel == DISK_ROW) {
                /*
                 * No check that nothing is heating: a run owns its screen, and none of the three a run can be
                 * on leads here - the left hold does nothing on SCREEN_MANUAL, takes SCREEN_RUN to the steps of
                 * the program and SCREEN_STEPS back to the run. So the settings cannot be open while anything
                 * heats.
                 */
                msc_present(true);
                go(SCREEN_DISK);
            } else {
                settings_was = settings_get(settings_sel);
                settings_editing = true;
            }
            break;
        default:
            break;
        }
        break;
    case SCREEN_PICK:
        switch (event) {
        case BUTTON_A_SHORT: move_sel(&pick_sel, &pick_view, PICK_ROWS, -1); break;
        case BUTTON_B_SHORT: move_sel(&pick_sel, &pick_view, PICK_ROWS, 1); break;
        case BUTTON_A_LONG:  go(SCREEN_LIST); break;
        case BUTTON_B_LONG:
            if (pick_sel == PICK_HAND_ROW) {
                go(SCREEN_MANUAL);
            } else if (pick_sel == PICK_EDIT_ROW) {
                go(SCREEN_PRESETS);
            } else {
                hold_dc = settings_get((uint8_t)(SETTING_PRESET_1 + pick_sel));
                clamp_hold();                           /* a preset stops at the limit of a plate already; this is
                                                           here in case the two limits ever part */
                start_run(UI_HOLD);
            }
            break;
        default:
            break;
        }
        break;
    case SCREEN_PRESETS:
        /* The order of the settings screen: the left hold undoes and goes back one level, the right hold keeps. */
        switch (event) {
        case BUTTON_A_SHORT:
            if (settings_editing) {
                preset_change(-1);
            } else {
                move_sel(&presets_sel, &presets_view, PRESETS, -1);
            }
            break;
        case BUTTON_B_SHORT:
            if (settings_editing) {
                preset_change(1);
            } else {
                move_sel(&presets_sel, &presets_view, PRESETS, 1);
            }
            break;
        case BUTTON_A_LONG:
            if (settings_editing) {
                settings_set((uint8_t)(SETTING_PRESET_1 + presets_sel), settings_was);
                settings_editing = false;
            } else {
                go(SCREEN_PICK);
            }
            break;
        case BUTTON_B_LONG:
            if (settings_editing) {
                settings_editing = false;
                settings_save();
            } else {
                settings_was = settings_get((uint8_t)(SETTING_PRESET_1 + presets_sel));
                settings_editing = true;
            }
            break;
        default:
            break;
        }
        break;
    case SCREEN_DISK:
        /* the volume goes back to the plate; the host may have changed it */
        if (event == BUTTON_A_LONG) {
            msc_present(false);
            disk_scan();
            go(SCREEN_SETTINGS);
        }
        break;
    case SCREEN_MANUAL:
        switch (event) {
        case BUTTON_A_SHORT: set_hold(-HOLD_STEP_DC); break;
        case BUTTON_B_SHORT: set_hold(HOLD_STEP_DC); break;
        case BUTTON_A_LONG:
            if (!running) {                             /* no leaving a run for the choice */
                go(SCREEN_PICK);
            }
            break;
        case BUTTON_B_LONG:
            if (running) {
                end_run("Stopped by hand", 0, LCD_RED, false);
            } else {
                start_run(UI_HOLD);
            }
            break;
        default:
            break;
        }
        break;
    case SCREEN_STEPS:
        switch (event) {
        case BUTTON_A_SHORT: scroll_steps(-1); break;
        case BUTTON_B_SHORT: scroll_steps(1); break;
        case BUTTON_A_LONG:  go(running ? SCREEN_RUN : SCREEN_LIST); break;
        case BUTTON_B_LONG:
            if (running) {
                end_run("Stopped by hand", 0, LCD_RED, false);
            } else {
                start_run(UI_PROFILE);
            }
            break;
        default:
            break;
        }
        break;
    case SCREEN_RUN:
        if (event == BUTTON_A_LONG) {                      /* looking at something is the left hold everywhere */
            go(SCREEN_STEPS);
        } else if (event == BUTTON_B_LONG) {
            end_run("Stopped by hand", 0, LCD_RED, false);
        }
        break;
    case SCREEN_END:
        /* Nothing here but leaving: the left hold goes back, as everywhere, and so does any tap, because the
         * summary has nothing else for the two taps to do. */
        if (event != BUTTON_B_LONG) {
            go(SCREEN_LIST);
        }
        break;
    }
}

/* The fan is the larger of the profile's M200 and the stock's NTC curve (plates only: PA3 of an adapter is its id
 * voltage); the LED shows the profile's M150. */
static void update_outputs(void)
{
    uint8_t fan = profile_running() ? run.fan_pct : 0;
    uint8_t curve_pct = sensed.m.cls == MODULE_PLATE ? fan_auto_pct(sensed.ntc_dc) : 0;
    const uint8_t *led = profile_running() ? run.led : (const uint8_t[3]){ 0, 0, 0 };

    fan = fan > curve_pct ? fan : curve_pct;
    if (fan != fan_applied) {
        fan_applied = fan;
        fan_set(fan);
    }
    if (led[0] != led_applied[0] || led[1] != led_applied[1] || led[2] != led_applied[2]) {
        for (unsigned i = 0; i < 3u; i++) {
            led_applied[i] = led[i];
        }
        led_set(led[0], led[1], led[2]);
    }
}

/* The profile runner's pass: the setpoint and the waits, the end of the profile, the beeps it asks for. */
static void run_profile(void)
{
    if (profile_running()) {
        uint32_t now = ticks_ms;
        enum profile_state st = profile_tick(&run, now, measured_dc(), &setpoint_dc);

        if (st == PROFILE_TOO_SLOW) {
            char title[BAR_LEN], msg[BAR_LEN];

            /* The step is named as the title bar names it, by its G-code line, and the run beeps once (profile.c). */
            put_str(put_int(put_str(title, "Step "), (int32_t)step_row() + 1), " was too slow");
            put_whole_c(put_str(msg, "It stuck at "), measured_dc());
            end_run(title, msg, LCD_RED, true);
        } else if (st == PROFILE_FINISHED) {
            char title[BAR_LEN], msg[BAR_LEN];

            put_str(put_name(title, run_name, SCREEN_BAR_CHARS - 8u), " is done");
            put_span(put_str(msg, "Took "), (now - run_start_ms) / 1000u);
            end_run(title, msg, LCD_GREEN, false);
        }
    }
}

/*
 * The heater follows the run: to the constant temperature with the boost, a new one ending the burst under way as the
 * stock's Heat does; or to the profile's setpoint without the boost, off during a K201 wait. A protection that trips
 * stops the run. Out of a run the heater is off.
 */
static void drive_heater(void)
{
    uint32_t now = ticks_ms;
    enum regulator_fault fault;

    if (state != UI_RUNNING) {
        if (regulator_active()) {
            regulator_stop();
        }
        return;
    }
    if (mode == UI_HOLD) {
        regulator_set_target(hold_dc, true, true);
    } else if (setpoint_dc == PROFILE_SETPOINT_OFF) {
        regulator_enable(false);
    } else {
        regulator_set_target(setpoint_dc, false, false);
        regulator_enable(true);
    }
    regulator_tick(now);
    fault = regulator_check(now);
    if (fault != REGULATOR_OK) {
        fault_run(fault_screen[fault].title, fault_screen[fault].advice);
    }
}

static void sound_beeps(void)
{
    uint8_t count = (uint8_t)(run.beeps + beeps_wanted);

    run.beeps = 0;
    beeps_wanted = 0;
    if (settings_get(SETTING_BEEP) == 0) {      /* muted: no sound and no wait either */
        return;
    }
    for (uint8_t n = count; n != 0; n--) {
        iwdg_kick();
        beep();
        delay_ms(100);
    }
}

/*
 * A line of the log whenever an adapter's tip reading changes by a whole degree, or stops being a temperature: the
 * glass shows whole degrees, and over USB the log is the only way to see them.
 */
static void log_tip(enum tip_state tip)
{
    static uint8_t said_cls;
    static int32_t said;
    uint32_t mag = (uint32_t)(sensed.temp_dc >= 0 ? sensed.temp_dc : -sensed.temp_dc);
    int32_t now = tip == TIP_OK ? (int32_t)(mag / 10u) * (sensed.temp_dc >= 0 ? 1 : -1) : INT32_MAX - tip;

    if (sensed.m.cls == said_cls && now == said) {
        return;
    }
    said_cls = sensed.m.cls;
    said = now;
    if (tip == TIP_OK) {
        log_printf("tip: %s %s%u.%u C, PC5 %u\n", module_adapter_name(sensed.m.cls), sensed.temp_dc < 0 ? "-" : "",
                   (unsigned)(mag / 10u), (unsigned)(mag % 10u), sensed.pc5);
    } else {
        log_printf("tip: %s %s, PC5 %u\n", module_adapter_name(sensed.m.cls),
                   tip == TIP_ABOVE_PEAK ? "above the peak of its line" : tip == TIP_SHORT ? "shorted" : "open",
                   sensed.pc5);
    }
}

/*
 * The thermocouple and the NTC of the module in the socket. An adapter's PC5 only reads the tip with PB12 and PA3 driven
 * high (LINES_TIP) and its cold junction only with PB12 low (LINES_NTC); the lines go back to where module_detect
 * left them. While the regulator heats an adapter the tip is the one it read at rest between bursts: a reading taken
 * in the middle of a burst is not one, and the lines are not ours to move then. A plate has both on the lines of its
 * own idle.
 */
static void read_temperature(void)
{
    struct tip_reading tip;

    if (sensed.m.cls < MODULE_SA80) {
        sensed.pc5 = adc_read_avg5(ADC_CH_PC5);
        sensed.ntc_dc = module_ntc_dc(sensed.pa3);
        sensed.temp_dc = module_plate_dc(sensed.m.subtype, sensed.pc5, sensed.ntc_dc);
        sensed.temp_known = sensed.m.cls == MODULE_PLATE;
        return;
    }
    if (!regulator_tip(&tip)) {
        unsigned back = module_lines_get();

        module_adapter_read(sensed.m.cls, &tip);
        module_lines_mode(back);
    }
    sensed.pc5 = tip.pc5;
    sensed.ntc_dc = tip.ntc_dc;
    sensed.temp_dc = tip.dc;
    sensed.tip = tip.state;
    sensed.temp_known = tip.state == TIP_OK;
    log_tip(tip.state);
}

/* Read the module and the sensors; a run does not outlive its module. */
static void read_sensors(void)
{
    /*
     * Not while the heater is mid-burst or mid-measurement: the id code read on PA3 through a tip that is carrying
     * the burst current can fall out of its 48-code window, and three misses turn a plate or an iron into "none" in
     * the middle of a run. This is not a switched-off check: a tip pulled out is still caught by the protections of
     * the regulator, the resistance outside its window and the open thermocouple on PC5, and between bursts - and
     * with no run - the module is read as ever.
     */
    if (heater_phase() == HEATER_IDLE) {
        module_detect(&sensed.m);
    }

    sensed.pa2 = adc_read_avg5(ADC_CH_PA2);
    sensed.pa3 = adc_read_avg5(ADC_CH_PA3);
    sensed.pc3 = adc_read_avg5(ADC_CH_PC3);
    sensed.pb0 = adc_read_avg5(ADC_CH_PB0);
    sensed.mcu_c = adc_mcu_temp_c();
    read_temperature();
    if (state != UI_RUNNING) {
        heater_check_input();           /* a DC jack switched on after boot takes over, but never during a run */
    }
    sensed.source = heater_source();
    sensed.vin_mv = heater_vin_mv();

    clamp_hold();
    if (state == UI_RUNNING && !module_same(&sensed.m, &run_module)) {
        const char *what = run_module.cls >= MODULE_SA80 ? "iron" : "plate";
        char title[BAR_LEN];

        put_str(put_str(put_str(title, "The "), what), sensed.m.cls == MODULE_NONE ? " was removed" : " was changed");
        fault_run(title, 0);
    }
}

/* Whole seconds of the planned time of the run that is left; a run that waits for the plate takes longer. */
static uint32_t planned_left_s(void)
{
    uint32_t done = chart_plan_until(&prof, run_start_dc, run.idx);
    uint32_t in_step = ticks_ms - run.t0_ms;

    done += in_step < run.dur_ms ? in_step : run.dur_ms;
    return prof_plan.total_ms > done ? (prof_plan.total_ms - done + 999u) / 1000u : 0;
}

/*
 * The message bar of a running profile (docs/UI.md 5): what the step is doing on the left, and on the right how much
 * of the planned time is left -- except while a step is past its planned time, where the right side counts down to
 * the moment the run gives up, and during a K201 wait, which the plan never counted. A run whose plan is used up
 * while it still waits for the plate says nothing on the right: "0 s left" would be a lie, and the run goes on.
 */
static void run_message(void)
{
    const struct profile_step *s = &prof.step[run.idx < prof.n_steps ? run.idx : 0];
    uint32_t wait_s = (run.left_ms + 999u) / 1000u;
    uint32_t left_s = planned_left_s();

    bar_msg_right[0] = '\0';
    if (left_s != 0u) {
        put_str(put_span(bar_msg_right, left_s), " left");
    }
    if (s->kind == PROFILE_WAIT) {
        put_whole_c(put_str(bar_msg, "Cooling to "), s->target_dc);
        bar_msg_right[0] = '\0';
        return;
    }
    switch (run.phase) {
    case PROFILE_PHASE_REACH:
        put_whole_c(put_str(bar_msg, "Reaching "), s->target_dc);
        put_mmss(put_str(bar_msg_right, "stops "), wait_s);
        break;
    case PROFILE_PHASE_SETTLE:
        put_str(put_int(put_str(bar_msg, "Settling, "), (int32_t)wait_s), " s");
        break;
    case PROFILE_PHASE_HOLD:
        put_str(put_int(put_str(bar_msg, "Holding, "), (int32_t)wait_s), " s");
        break;
    default:
        put_whole_c(put_str(bar_msg, s->target_dc >= run.from_dc ? "Warming to " : "Cooling to "), s->target_dc);
        break;
    }
}

/* Which step of how many against the right edge of the title bar, as "4/5": the name of the program needs the rest. */
static void put_step_of(char *p, unsigned row)
{
    p = put_int(p, (int32_t)row + 1);
    put_int(put_str(p, "/"), (int32_t)n_step_rows);
}

/* The module against the right edge of the title bar: a plate's own name, or which adapter is in the socket. */
static void put_module(char *p)
{
    if (sensed.m.cls == MODULE_PLATE) {
        if (sensed.m.name_valid) {
            put_name(p, sensed.m.name, 10u);
        }
    } else if (sensed.m.cls != MODULE_NONE) {
        put_str(p, module_adapter_name(sensed.m.cls));
    }
}

/*
 * The summary of a program, which the list and its steps both put in the message bar (docs/UI.md 5). The words of
 * the layout there, "5 steps, up to 235C, 7 min", are 25 characters only while the counts are one digit; the bar
 * holds 26 and cuts the rest, so "up to" goes and the worst case, "32 steps, 400C, 71582 min", is 25.
 */
static void put_summary(void)
{
    char *p = put_str(put_int(bar_msg, (int32_t)prof_plan.rows), " steps, ");

    p = put_whole_c(p, prof_plan.peak_dc);
    put_span(put_str(p, ", "), (prof_plan.total_ms + 999u) / 1000u);
}

/* The message bar of a program standing: the red line of the last refusal, what stops a start, or the summary. */
static void program_message(struct screen *s, const char *block)
{
    const char *problem = program_block();

    if (notice[0] != '\0') {
        put_str(bar_msg, notice);
        s->msg_color = LCD_RED;
    } else if (block != 0) {
        put_str(bar_msg, block);
    } else if (problem != 0) {
        put_str(bar_msg, problem);
    } else {
        put_summary();
    }
}

/* The row of the step that runs, and the page of the steps screen moved to show it when the step changed. */
static unsigned running_row(void)
{
    unsigned row = step_row();

    if (row != followed_row) {
        followed_row = (uint8_t)row;
        steps_view = page_of(steps_view, (uint8_t)row, n_step_rows);
    }
    return row;
}

/*
 * The watts the plate takes this second: over the regulator's period, not of the burst inside it, because a burst
 * is a fraction of a period and the power of the burst alone would read 0 for most of a second of holding a
 * temperature. Nothing when nothing heats: the last burst of a run that is over is not taken now.
 */
static uint16_t power_now_w(void)
{
    return state == UI_RUNNING ? (uint16_t)(heater_power_w() * regulator_output_pct() / 100u) : 0;
}

/* The two lines of watts beside the big temperature: what the plate takes this second and what the input allows. */
static void show_power(struct screen *s)
{
    s->power_shown = true;
    s->power_w = power_now_w();
    s->power_max_w = (uint16_t)heater_power_limit_w(sensed.m.cls);
    s->power_from_usb = heater_source() == SOURCE_USB;
}

/* The screen that is open now (docs/UI.md 5), filled for screen.c to paint. */
static void build_screen(struct screen *s)
{
    bool running = state == UI_RUNNING;
    bool prof_ok = profile_ready();
    const char *block = start_block();

    /* The program of the steps screen may vanish when the host rewrites the disk; home is always there. */
    if (screen_now == SCREEN_STEPS && !running && !prof_ok) {
        screen_now = SCREEN_LIST;
    }
    bar_title[0] = bar_title_right[0] = bar_msg[0] = bar_msg_right[0] = '\0';
    *s = (struct screen){ 0 };
    s->id = screen_now;
    s->running = running;
    s->title_color = LCD_YELLOW;
    s->msg_color = LCD_WHITE;
    s->plate_known = sensed.temp_known;
    s->plate_dc = (int16_t)sensed.temp_dc;
    s->set_dc = hold_dc;
    s->sel = -1;

    switch (screen_now) {
    case SCREEN_LIST: {
        unsigned n = list_count();
        const struct disk_file *f = sel_file();

        for (unsigned i = 0; i < n && i < LIST_ROWS; i++) {
            bool file = i != 0 && i != n - 1u;

            list_rows[i].text = i == 0 ? "Manual heating" : file ? file_title(disk_file(i - 1u)) : "Settings";
            list_rows[i].bad = file && !disk_file(i - 1u)->valid;
        }
        s->rows = list_rows;
        s->n_rows = (uint8_t)(n < LIST_ROWS ? n : LIST_ROWS);
        list_view = page_of(list_view, sel_row, n);
        s->view = list_view;
        s->sel = (int8_t)sel_row;
        s->can_start = can_start(prof_ok);
        put_name(bar_title, f != 0 ? file_title(f) : sel_settings() ? "Settings" : "Manual heating", SCREEN_BAR_CHARS);
        if (sel_settings()) {
            /* the settings row has nothing to say, and no start: the message bar stays empty */
        } else if (f != 0) {
            program_message(s, block);
        } else if (disk_count() == 0) {
            /* The list is never empty, but the disk may be; with the disk mode off there is nothing to copy over. */
            put_str(bar_msg, "USB disk is in settings");
        } else {
            put_str(bar_msg, "Pick a temperature");
        }
        break;
    }
    case SCREEN_PICK:
        put_str(bar_title, "Manual heating");
        preset_rows();
        s->rows = pick_rows;
        s->n_rows = PICK_ROWS;
        pick_view = page_of(pick_view, pick_sel, PICK_ROWS);
        s->view = pick_view;
        s->sel = (int8_t)pick_sel;
        s->can_start = can_start(prof_ok);
        if (pick_sel == PICK_EDIT_ROW) {
            put_str(bar_msg, "Right opens them to edit");
        } else if (pick_sel == PICK_HAND_ROW) {
            put_str(bar_msg, "Right sets it with buttons");
        } else if (notice[0] != '\0' || last_fault[0] != '\0') {
            put_str(bar_msg, notice[0] != '\0' ? notice : last_fault);
            s->msg_color = LCD_RED;
        } else if (block != 0) {
            put_str(bar_msg, block);
        } else {
            put_whole_c(put_str(bar_msg, "Right heats to "), settings_get((uint8_t)(SETTING_PRESET_1 + pick_sel)));
        }
        break;
    case SCREEN_PRESETS:
        put_str(bar_title, "Presets");
        preset_rows();
        s->rows = pick_rows;
        s->n_rows = PRESETS;
        presets_view = page_of(presets_view, presets_sel, PRESETS);
        s->view = presets_view;
        s->sel = (int8_t)presets_sel;
        s->editing = settings_editing;
        if (settings_editing) {
            put_str(bar_msg, "Right keeps, left undoes");
        }
        break;
    case SCREEN_MANUAL:
        put_str(bar_title, "Manual heating");
        put_module(bar_title_right);
        show_power(s);
        s->can_start = can_start(prof_ok);
        if (running) {
            s->chart = chart_data();
            if (sensed.temp_dc > hold_dc + MANUAL_TOL_DC) {
                put_whole_c(put_str(bar_msg, "Cooling to "), hold_dc);
            } else if (sensed.temp_dc < hold_dc - MANUAL_TOL_DC) {
                put_whole_c(put_str(bar_msg, "Heating to "), hold_dc);
            } else {
                put_str(bar_msg, "At temperature");
                s->msg_color = LCD_GREEN;
            }
            /* No limit of time in this mode (docs/SPEC.md 1), so the right side counts up, not down. */
            put_span(put_str(bar_msg_right, "for "), (ticks_ms - run_start_ms) / 1000u);
        } else if (notice[0] != '\0' || last_fault[0] != '\0') {
            put_str(bar_msg, notice[0] != '\0' ? notice : last_fault);
            s->msg_color = LCD_RED;
        } else if (block != 0) {
            put_str(bar_msg, block);
        } else {
            put_str(bar_msg, "Ready to heat");
        }
        break;
    case SCREEN_SETTINGS:
        put_str(bar_title, "Settings");
        s->rows = settings_rows;
        s->n_rows = SETTINGS_ROWS;
        settings_view = page_of(settings_view, settings_sel, SETTINGS_ROWS);
        s->view = settings_view;
        s->sel = (int8_t)settings_sel;
        s->editing = settings_editing;
        s->action = settings_sel == DISK_ROW;
        if (settings_editing) {
            put_str(bar_msg, "Right keeps, left undoes");
        }
        break;
    case SCREEN_DISK:
        put_str(bar_title, "USB disk");
        put_str(bar_msg, "The computer has the disk");
        break;
    case SCREEN_STEPS:
        s->rows = step_rows;
        s->n_rows = n_step_rows;
        s->can_start = can_start(prof_ok);
        if (running) {
            unsigned row = running_row();

            s->sel = (int8_t)row;
            put_name(bar_title, run_name, SCREEN_BAR_CHARS);
            put_step_of(bar_title_right, row);
            run_message();
        } else {
            const struct disk_file *f = sel_file();

            put_name(bar_title, f != 0 ? file_title(f) : "", SCREEN_BAR_CHARS);
            program_message(s, block);
        }
        steps_view = page_of(steps_view, steps_view, n_step_rows);
        s->view = steps_view;
        break;
    case SCREEN_RUN:
        put_name(bar_title, run_name, SCREEN_BAR_CHARS);
        put_step_of(bar_title_right, running_row());
        run_message();
        show_power(s);
        s->chart = chart_data();
        break;
    case SCREEN_END:
        put_str(bar_title, end_title);
        put_str(bar_msg, end_msg);
        s->title_color = end_color;
        s->msg_color = end_color;
        s->chart = chart_data();
        break;
    }
    s->title = bar_title;
    s->title_right = bar_title_right[0] != '\0' ? bar_title_right : 0;
    s->msg = bar_msg;
    s->msg_right = bar_msg_right[0] != '\0' ? bar_msg_right : 0;
}

static bool same_text(const char *a, const char *b)
{
    while (*a == *b && *a != '\0') {
        a++;
        b++;
    }
    return *a == *b;
}

/*
 * One bar as the glass shows it, its two parts into left_out and right_out: the right part against the right edge,
 * cut to the width of the bar, and the left part cut where that one begins and a blank before it -- the arithmetic
 * of bar() in fw/app/screen.c. The log and the command channel are read instead of the glass, so they have to lose
 * the same characters the glass loses.
 */
static void cut_bar(const char *left, const char *right, char *left_out, char *right_out)
{
    unsigned rl = 0;
    unsigned room;

    while (right != 0 && right[rl] != '\0' && rl < SCREEN_BAR_CHARS) {
        rl++;
    }
    room = rl + 1u < SCREEN_BAR_CHARS ? SCREEN_BAR_CHARS - rl - 1u : 0u;
    put_name(left_out, left != 0 ? left : "", rl != 0 ? room : SCREEN_BAR_CHARS);
    put_name(right_out, rl != 0 ? right : "", rl);
}

/* The same bar on one line, the blank between its parts. */
static char *put_bar(char *p, const char *left, const char *right)
{
    char l[SCREEN_BAR_CHARS + 1u], r[SCREEN_BAR_CHARS + 1u];

    cut_bar(left, right, l, r);
    p = put_str(p, l);
    if (r[0] != '\0') {
        p = put_str(put_str(p, " "), r);
    }
    return p;
}

/* The bars of the screen just built as the glass shows them, for the screen line of the log and for MEASure?. */
static void keep_bars(const struct screen *s)
{
    put_bar(shown_title, s->title, s->title_right);
    cut_bar(s->msg, s->msg_right, shown_msg, shown_msg_right);
}

/*
 * The screen as one line of the log: the log is one way to see what is on the glass, so every change of it goes in
 * there, as the six lines of the screen before this one did. What is on the line is what the glass shows: which
 * screen, both bars (keep_bars() has cut them as the glass does), the big temperature or the selected row, and the
 * scales of the chart.
 */
static void log_screen(const struct screen *s)
{
    static const char *const name[] = {
        [SCREEN_LIST] = "list", [SCREEN_MANUAL] = "manual", [SCREEN_STEPS] = "steps",
        [SCREEN_RUN] = "run", [SCREEN_END] = "end", [SCREEN_SETTINGS] = "settings", [SCREEN_DISK] = "disk",
        [SCREEN_PICK] = "pick", [SCREEN_PRESETS] = "presets",
    };
    char line[sizeof logged];
    char *p = put_str(put_str(line, "scr "), name[s->id]);

    /* Which of the two the right button offers, as the log words it: docs/UI.md 5 takes start away, it does not grey it. */
    p = put_str(p, s->running ? " stop" : s->can_start ? " start" : "");
    p = put_str(p, s->editing ? " edit" : "");
    p = put_str(put_str(p, " | "), shown_title);
    p = put_bar(put_str(p, " | "), shown_msg, shown_msg_right);
    if (s->rows != 0) {
        /* The page that is on the glass, from the row the view starts at, the selected one marked as docs/UI.md 2
         * marks it: on the glass it is drawn inverted, here it carries the '>' of the layouts of docs/UI.md 5. */
        p = put_int(put_str(p, " | "), (int32_t)s->n_rows);
        p = put_str(p, " rows:");
        for (unsigned r = 0; r < SCREEN_ROWS_SEEN && s->view + r < s->n_rows; r++) {
            unsigned i = s->view + r;

            p = put_str(p, (int)i == s->sel ? " >" : " ");
            p = put_name(p, s->rows[i].text, SCREEN_ROW_CHARS);
        }
    } else if (s->id == SCREEN_DISK) {
        /* Its field holds a picture, not a number: a temperature here would be a line a second
         * while the plate cools, which would push everything else out of the 1 KB log. */
    } else if (s->plate_known) {
        p = put_whole_c(put_str(p, " | "), s->plate_dc);
    } else {
        p = put_str(p, " | --C");
    }
    if (s->chart != 0) {
        p = put_int(put_str(p, " | chart "), (int32_t)chart_filled());
        p = put_int(put_str(p, " cols, "), (int32_t)chart_seconds_a_column());
        p = put_int(put_str(p, " s/col, "), s->chart->lo);
        p = put_int(put_str(p, "-"), s->chart->hi);
        p = put_str(p, "C");
    } else if (s->id == SCREEN_MANUAL) {
        p = put_whole_c(put_str(p, " | set "), s->set_dc);
    }
    (void)p;
    if (!same_text(line, logged)) {
        log_printf("%lu s: %s\n", ticks_ms / 1000u, line);
        put_str(logged, line);
    }
}

/* Draw the screen that is open and, when it differs from the last one logged, put it in the log. */
static void redraw(void)
{
    struct screen s;

    build_screen(&s);
    screen_draw(&s);
    keep_bars(&s);
    log_screen(&s);
}

static void log_sensors(void)
{
    static const char *const source_names[] = { [SOURCE_NONE] = "none", [SOURCE_DC] = "DC", [SOURCE_USB] = "USB-C" };
    int16_t xyz[3];

    /* PA3 only for a plate: on an adapter the pin is the lines' own, and what it reads depends on the mode the
     * last operation left them in, so the number would say nothing about a sensor. */
    if (sensed.m.cls == MODULE_PLATE) {
        log_printf("sensors: VIN %lu mV %s, MCU %d C, PA2 %u PA3 %u PC3 %u PC5 %u PB0 %u\n", (unsigned long)sensed.vin_mv,
                   source_names[sensed.source], (int)sensed.mcu_c, sensed.pa2, sensed.pa3, sensed.pc3, sensed.pc5,
                   sensed.pb0);
    } else {
        log_printf("sensors: VIN %lu mV %s, MCU %d C, PA2 %u PC3 %u PC5 %u PB0 %u\n", (unsigned long)sensed.vin_mv,
                   source_names[sensed.source], (int)sensed.mcu_c, sensed.pa2, sensed.pc3, sensed.pc5, sensed.pb0);
    }
    if (tilt_read(xyz)) {
        log_printf("tilt: x %d y %d z %d\n", xyz[0], xyz[1], xyz[2]);
    } else {
        log_printf("tilt: no answer\n");
    }
}
/* ---- What the command channel asks of the interface (ui.h) ---- */

enum ui_run ui_run(void)
{
    if (state == UI_RUNNING) {
        return mode == UI_HOLD ? UI_RUN_HEAT : UI_RUN_PROG;
    }
    return screen_now == SCREEN_END ? UI_RUN_END : disk_mode() ? UI_RUN_DISK : UI_RUN_IDLE;
}

void ui_status(struct ui_status *st)
{
    bool running = state == UI_RUNNING;
    unsigned source = heater_source();
    const char *block = start_block();
    uint32_t mv, ma;

    st->run = ui_run();
    st->module = sensed.m;
    st->temp_known = sensed.temp_known;
    st->temp_dc = (int16_t)sensed.temp_dc;
    st->heating = running && (mode == UI_HOLD || setpoint_dc != PROFILE_SETPOINT_OFF);
    st->setpoint_dc = mode == UI_HOLD ? hold_dc : setpoint_dc;
    st->power_w = power_now_w();
    st->available_w = (uint16_t)heater_power_limit_w(sensed.m.cls);
    st->input = source == SOURCE_DC ? UI_INPUT_DC : source != SOURCE_USB ? UI_INPUT_NONE
              : pd_contract(&mv, &ma) ? UI_INPUT_PD : UI_INPUT_USB;
    st->vin_mv = sensed.vin_mv;
    st->file = running || screen_now == SCREEN_END ? run_file : "";
    st->step = profile_running() ? step_row() + 1u : 0;
    st->steps = profile_running() ? n_step_rows : 0;
    st->elapsed_s = running ? (ticks_ms - run_start_ms) / 1000u : screen_now == SCREEN_END ? run_s : 0;
    st->title = shown_title;
    st->msg = shown_msg;
    st->msg_right = shown_msg_right;
    st->block = disk_mode() ? "USB disk mode is on" : block != 0 ? block : "";    /* HEAT ON gets -200 there */
}

int16_t ui_max_dc(void)
{
    return max_dc();
}

/* A start from the channel leaves whatever screen is open: a value open for editing there goes back to what it held
 * when it was opened, as the left hold puts it back, so the screen is not found half edited later. */
static void drop_edit(void)
{
    if (!settings_editing) {
        return;
    }
    if (screen_now == SCREEN_SETTINGS) {
        settings_set(settings_sel, settings_was);
        settings_row(settings_sel);
    } else if (screen_now == SCREEN_PRESETS) {
        settings_set((uint8_t)(SETTING_PRESET_1 + presets_sel), settings_was);
    }
    settings_editing = false;
}

void ui_set_manual(int16_t dc)
{
    hold_dc = dc;
    set_hold(0);
    redraw_asked = true;                            /* the manual screen, should it be open, shows it */
}

int16_t ui_manual(void)
{
    return hold_dc;
}

const char *ui_heat(void)
{
    const char *refused;

    drop_edit();
    go(SCREEN_MANUAL);
    refused = start_run(UI_HOLD);
    redraw_asked = true;                            /* a refusal changes only the message bar of an open screen */
    return refused;
}

const char *ui_run_program(unsigned index)
{
    const char *refused;

    drop_edit();
    sel_row = (uint8_t)(index + 1u);
    list_view = page_of(list_view, sel_row, list_count());
    go(SCREEN_LIST);
    refused = start_run(UI_PROFILE);
    redraw_asked = true;                            /* as in ui_heat() */
    return refused;
}

void ui_stop(void)
{
    if (state == UI_RUNNING) {
        end_run("Stopped by hand", 0, LCD_RED, false);
    }
}

void ui_setting(uint8_t s, int16_t v)
{
    settings_set(s, v);
    settings_save();
    if (s < SETTING_SHOWN) {
        settings_row(s);                            /* the row of the settings screen, should it be open */
    }
    redraw_asked = true;
}

/* The waits of the display and module drivers do the USB work that needs SPI1: the display is between transfers. */
void board_idle(void)
{
    msc_work();
}

uint32_t board_ms(void)
{
    return ticks_ms;
}

int main(void)
{
    uint32_t next_report_ms = 0, next_sensor_log_ms = 0;
    uint32_t blocks_seen = 0, writes_seen = 0, last_write_ms = 0;
    bool rescan = false;

    iwdg_kick();
    systick_start(true);
    __enable_irq();
    log_init();
    log_printf("start: build %lu\n", (unsigned long)vectors[VECTOR_ID_WORD]);
    spi1_init();
    lcd_init();
    adc_init();
    heater_init();
    settings_load();
    tilt_init();
    pd_init();
    pd_start();
    module_init();
    led_init();
    fan_init(ticks_ms);
    buttons_init();
    log_printf("init: panel rev %u, adc offset %d\n", lcd_panel_rev(), adc_offset());
    disk_scan();
    iwdg_kick();
    usb_init();
    usb_irq_enable();
    ble_init();                                     /* the command channel, or the log in a BTLOG=1 build */
    for (;;) {
        enum ui_state state_before = state;
        enum screen_id screen_before = screen_now;
        bool redraw_now, rescan_now = false;
        uint8_t event;

        iwdg_kick();
        /* First in the pass, so that what a command changes is drawn by the end of it, before the pipe's next command
         * reads the screen: the press of a SYSTem:KEY is taken right below. */
        scpi_poll();
        usb_serial_poll();
        event = buttons_take();
        redraw_now = event != 0 || redraw_asked;
        redraw_asked = false;
        msc_work();
        pd_poll();
        ble_poll();
        /*
         * A charger that renegotiates gives the plate another voltage and another power: the peak VIN the duty
         * limit rests on belongs to the contract that is gone, so it is dropped and sampled again, and the limit
         * comes out of the contract that is live now (heater.c, power_limit_w).
         */
        if (heater_source() == SOURCE_USB) {
            uint32_t mv = 0, ma = 0;

            pd_contract(&mv, &ma);
            if (mv != pd_mv_seen || ma != pd_ma_seen) {
                pd_mv_seen = mv;
                pd_ma_seen = ma;
                heater_forget_vin_peak();
                heater_request_vin_sampling();
            }
        }
        while (event != 0) {                        /* every press queued since the last pass, in its turn */
            press(event);
            event = buttons_take();
        }
        /* The host's writes are read once it has stopped writing; a write of the channel is over when its command is,
         * so the list follows it in this pass, before the pipe's next command. */
        if (msc_blocks_written() != blocks_seen) {
            blocks_seen = msc_blocks_written();
            last_write_ms = ticks_ms;
            rescan = true;
        }
        if (disk_writes() != writes_seen) {
            writes_seen = disk_writes();
            rescan_now = true;
        }
        if (!disk_mode() && (rescan_now || (rescan && ticks_ms - last_write_ms >= DISK_SETTLE_MS))) {
            rescan = false;
            disk_scan();
            /* The list moved under the selection: read the file of the row again, and keep the row inside the list. */
            prof_file = NO_FILE;
            if (sel_row >= list_count()) {
                sel_row = (uint8_t)(list_count() - 1u);
            }
            list_view = page_of(list_view, sel_row, list_count());
            redraw_now = true;
        }
        if ((int32_t)(ticks_ms - next_report_ms) >= 0) {
            read_sensors();
            next_report_ms += REPORT_PERIOD_MS;
            redraw_now = true;
            /* One sample of the plate a second, which the chart takes when the column it belongs to has none yet. */
            if (state == UI_RUNNING) {
                if (mode == UI_HOLD) {
                    chart_manual_set(hold_dc);
                }
                chart_sample(measured_dc(), ticks_ms);
            }
            if ((int32_t)(ticks_ms - next_sensor_log_ms) >= 0) {
                log_sensors();
                next_sensor_log_ms += SENSOR_LOG_MS;
            }
        }
        run_profile();
        drive_heater();
        update_outputs();
        sound_beeps();
        if (redraw_now || state != state_before || screen_now != screen_before) {
            redraw();
        }
        /* Last, so the lines this pass logged are in the file before the next one starts. */
        if (state == UI_RUNNING) {
            runlog_poll();
        }
    }
}
