/*
 * Application for the Miniware MHP50. The loader (fw/loader/) starts it at 0x08012000. It chooses the power input once
 * (heater.c), starts the screen, the fan, the LED and the two buttons, and once a second reads the module in the
 * socket and the sensors. Any module offers two modes: a constant temperature set with the buttons (A and B, 5 C a
 * press) or a profile picked from the .gcode files on the disk (A and B pick the file); a long A changes the mode, a
 * long B starts and stops. The profile runner (profile.c) walks the setpoint by time, keeps a heating step going until
 * the plate has reached it, and asks for the fan, the LED and the beeps of the profile's M200, M150 and K150, which
 * this file applies; a step that has not reached its target by its limit stops the run with "Step N too slow".
 *
 * A plate heats in both modes through the stock's regulator (regulator.c) and heater (heater.c): to the constant
 * temperature with the boost of the stock's Heat, or to the profile's setpoint without it, off during a K201 wait.
 * A start is refused for an adapter ("Adapter: no heat"), unless the input is the DC jack at 8 V or more ("Low
 * voltage"), without an answer from the tilt sensor ("No tilt sensor") and when the heater resistance measured in
 * idle is outside 2.00-10.00 ohm ("No plate"). The stock's protections stop the run and say why on line 3: no plate
 * (the thermocouple open, or R outside 2.00-7.00 ohm), the plate tilted ("Over turn"), the module body above 80 C
 * ("Body hot"), VIN below 8 V twice or below 4.5 V once ("Low voltage"); so do a module lost or changed and a tilt
 * sensor that stops answering. The stock's TIME OVER is left out by the owner's choice: constant temperature heats
 * until it is stopped (docs/SPEC.md 1). A stop, the end of a profile or a fault turns the heater off at once.
 *
 * The six lines of the screen go into the text log in the noinit RAM ring whenever they change, the regulator a line
 * every period. The same text goes onto the plate's own disk as the run writes it, in RUNLOG.TXT (runlog.c), so the
 * log of the last run is there for a computer to read; the file holds that run and nothing of the one before it.
 * The application answers the vendor requests of mhp50.h over USB: info, memory reads, reads of the external W25Q64,
 * a button press, a file uploaded onto the disk, reset, clearing the fault record. Whatever faults ends in fault.c,
 * which resets into the loader.
 *
 * Over the same USB the host sees the stock disk (msc.c) and writes profile files onto it; the firmware reads it
 * (disk.c), listing the G-code files at the start and again once the host has stopped writing for a second, and
 * writes it only with the heater off: the room for the run's log, and a file uploaded over USB, which is refused
 * while a run is going. USB runs in its interrupt; what needs SPI1 (the W25Q64 reads and writes) waits for the main
 * loop and board_idle().
 *
 * Nothing here touches PC0-PC2.
 */

#include "adc.h"
#include "board.h"
#include "buttons.h"
#include "disk.h"
#include "fan.h"
#include "fonts.h"
#include "heater.h"
#include "lcd.h"
#include "led.h"
#include "log.h"
#include "mhp50.h"
#include "module.h"
#include "msc.h"
#include "profile.h"
#include "regulator.h"
#include "runlog.h"
#include "tilt.h"
#include "usb.h"
#include "spi.h"

#define REPORT_PERIOD_MS    1000u
#define SENSOR_LOG_MS       10000u          /* the raw sensor line goes into the log this often */
#define DISK_SETTLE_MS      1000u           /* no block written for this long: the host is done, the disk is read again */
#define LINE_LEN            32u             /* a screen line: 26 characters of 6 px fit 160 px */
#define LINES               6u
#define BUTTON_ALL          (BUTTON_A_SHORT | BUTTON_A_LONG | BUTTON_B_SHORT | BUTTON_B_LONG)

/* The setpoint after the start, its step, and the limits (docs/mhp50.md 5), in 0.1 C. */
#define HOLD_START_DC       1000
#define HOLD_STEP_DC        50
#define MIN_DC              500
#define PLATE_MAX_DC        3500
#define ADAPTER_MAX_DC      4000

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

static bool app_in_request(const struct usb_setup *s, uint8_t *reply, uint16_t *len)
{
    uint32_t address = usb_setup_addr(s);

    if (s->bRequest != REQ_SPI_READ || address >= W25Q64_SIZE || s->wLength > W25Q64_SIZE - address) {
        return false;
    }
    w25q_read(address, reply, s->wLength);
    *len = s->wLength;
    return true;
}

/* Set by a request to write the disk that was refused because a run is going; the main loop says so in the log. */
static volatile bool write_refused;

/* Set by REQ_FORMAT; the main loop does the writing, where nothing heats. */
static volatile bool format_wanted;

/* Whether a run is going, for the request handler below: state is set further down this file. */
static bool run_going(void);

static bool app_out_request(const struct usb_setup *s, const uint8_t *data, uint16_t len)
{
    switch (s->bRequest) {
    case REQ_BUTTON:
        if (len != 0 || s->wIndex != 0 || s->wValue == 0 || (s->wValue & ~BUTTON_ALL) != 0) {
            return false;
        }
        buttons_inject((uint8_t)s->wValue);
        return true;
    /* An upload only stages bytes here; disk_put_work() writes the file from the main loop, with nothing heating. */
    case REQ_PUT_BEGIN:
        if (run_going()) {
            write_refused = true;
            return false;
        }
        return disk_put_begin(data, len);
    case REQ_PUT_DATA:
        return disk_put_data(usb_setup_addr(s), data, len);
    case REQ_PUT_END:
        if (run_going()) {
            write_refused = true;
            return false;
        }
        return len == 0 && disk_put_end(usb_setup_addr(s));
    case REQ_FORMAT:
        if (len != 0 || s->wValue != 0 || s->wIndex != 0) {
            return false;
        }
        if (run_going()) {
            write_refused = true;
            return false;
        }
        format_wanted = true;
        return true;
    default:
        return false;
    }
}

static const struct usb_config usb_config = {
    .mode = MODE_APP,
    .in_request = app_in_request,
    .out_request = app_out_request,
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

/* v in tenths, as "-1.5". */
static char *put_tenths(char *p, int32_t v)
{
    uint32_t u = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;

    if (v < 0) {
        *p++ = '-';
    }
    p = put_int(p, (int32_t)(u / 10u));
    *p++ = '.';
    return put_int(p, (int32_t)(u % 10u));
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

/* Whole seconds as mm:ss, or as h:mm:ss from an hour on. */
static char *put_time(char *p, uint32_t s)
{
    if (s >= 3600u) {
        p = put_int(p, (int32_t)(s / 3600u));
        *p++ = ':';
        s %= 3600u;
    }
    *p++ = (char)('0' + s / 600u);
    *p++ = (char)('0' + s / 60u % 10u);
    *p++ = ':';
    *p++ = (char)('0' + s % 60u / 10u);
    *p++ = (char)('0' + s % 10u);
    *p = '\0';
    return p;
}

enum ui_mode { UI_HOLD, UI_PROFILE };
enum ui_state { UI_IDLE, UI_RUNNING, UI_DONE };

/* What the last read_sensors() read. */
static struct {
    struct module m;
    int32_t plate_dc;                       /* 0.1 C, meaningful for a plate only */
    int32_t ntc_dc;
    int32_t mcu_c;
    uint16_t pa2, pa3, pc3, pc5, pb0;
    unsigned source;
    uint32_t vin_mv;
} sensed;

static enum ui_mode mode = UI_HOLD;
static volatile enum ui_state state = UI_IDLE;      /* run_going() reads it in the USB interrupt */
static int16_t hold_dc = HOLD_START_DC;
static unsigned selected;                   /* the file of the list that profile mode would run */
static struct profile prof;
static struct profile_run run;
static int16_t setpoint_dc;                 /* of the run; PROFILE_SETPOINT_OFF during a K201 wait */
static struct module run_module;            /* the module the run began with */
static uint32_t run_start_ms;
static uint32_t run_s;                      /* seconds of the finished run */
static char notice[LINE_LEN];               /* what line 3 says until the next button event */
static char run_name[PROFILE_NAME_LEN];     /* what line 2 shows for the profile that runs or has run */
static uint8_t fan_applied;
static uint8_t led_applied[3];
static char logged[LINES * (LINE_LEN + 3u)];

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

/* The plate temperature for the profile runner; an adapter has no reading yet. */
static int16_t measured_dc(void)
{
    return sensed.m.cls == MODULE_PLATE ? (int16_t)sensed.plate_dc : 0;
}

static bool profile_running(void)
{
    return state == UI_RUNNING && mode == UI_PROFILE;
}

static bool run_going(void)
{
    return state == UI_RUNNING;
}

static void set_notice_bad_file(unsigned line)
{
    char *p = put_str(notice, "Bad file");

    if (line != 0) {
        put_int(put_str(p, ", line "), (int32_t)line);
    }
}

/* What line 3 says when the heating is refused or stopped, by enum regulator_fault. */
static const char *const fault_text[] = {
    [REGULATOR_NO_PLATE] = "No plate", [REGULATOR_OVER_TURN] = "Over turn", [REGULATOR_BODY_HOT] = "Body hot",
    [REGULATOR_LOW_VOLTAGE] = "Low voltage", [REGULATOR_NO_TILT] = "No tilt sensor",
};

static void stop_run(const char *reason)
{
    regulator_stop();
    state = UI_IDLE;
    put_str(notice, reason);
    log_printf("run stopped%s%s\n", reason[0] != '\0' ? ": " : "", reason);
    runlog_end();
}

static void start_run(void)
{
    uint32_t now = ticks_ms;
    uint32_t log_from = noinit.log.head;    /* the run's file holds the log from here on, the start itself included */
    enum regulator_fault refusal;

    if (sensed.m.cls == MODULE_NONE) {
        put_str(notice, "No module");
        return;
    }
    if (sensed.m.cls != MODULE_PLATE) {
        put_str(notice, "Adapter: no heat");
        return;
    }
    if (mode == UI_PROFILE) {
        unsigned line = 0;

        if (disk_count() == 0) {
            put_str(notice, "No files");
            return;
        }
        if (!disk_file(selected)->valid || !disk_load(selected, &prof)) {
            set_notice_bad_file(disk_file(selected)->valid ? prof.err_line : disk_file(selected)->err_line);
            return;
        }
        /* The runner waits for the temperature of a plate; a module whose temperature we cannot read yet
         * would walk the profile by time. Only a plate reaches this line, the rest is refused above. */
        line = profile_start(&run, &prof, MIN_DC, max_dc(), measured_dc(), sensed.m.cls == MODULE_PLATE, now);
        if (line != 0) {
            put_int(put_str(notice, "Refused, line "), (int32_t)line);
            return;
        }
        setpoint_dc = PROFILE_SETPOINT_OFF;
        put_name(run_name, prof.name[0] != '\0' ? prof.name : disk_file(selected)->name, sizeof run_name - 1u);
    }
    /* The last checks, before the heater is armed: the DC jack at 8 V or more, the tilt sensor, R in idle. */
    refusal = regulator_start(sensed.m.subtype, now);
    if (refusal != REGULATOR_OK) {
        put_str(notice, fault_text[refusal]);
        return;
    }
    run_module = sensed.m;
    run_start_ms = now;
    state = UI_RUNNING;
    /* Nothing may write the volume for the length of the run, and the host is not waiting for an answer any more:
     * what it staged before the run is dropped here rather than carried out when the run ends. */
    if (disk_put_drop()) {
        log_printf("disk: the staged upload is dropped, a run is starting\n");
    }
    if (format_wanted) {
        format_wanted = false;
        log_printf("disk: the format is dropped, a run is starting\n");
    }
    /* The heater is armed but off until the first regulator_tick() below in the loop, so the FatFs writes that make
     * room for the run's log still happen with nothing heating. */
    runlog_begin(log_from);
    log_printf("run started\n");
}

static void press(uint8_t event)
{
    int step = event == BUTTON_B_SHORT ? 1 : -1;

    switch (event) {
    case BUTTON_A_SHORT:
    case BUTTON_B_SHORT:
        if (mode == UI_HOLD) {
            hold_dc = (int16_t)(hold_dc + step * HOLD_STEP_DC);
            clamp_hold();
        } else if (state == UI_IDLE && (int)selected + step >= 0 && (int)selected + step < (int)disk_count()) {
            selected = (unsigned)((int)selected + step);
        }
        break;
    case BUTTON_A_LONG:
        if (state == UI_IDLE) {
            mode = mode == UI_HOLD ? UI_PROFILE : UI_HOLD;
        }
        break;
    case BUTTON_B_LONG:
        if (state == UI_RUNNING) {
            stop_run("");
        } else {
            start_run();
        }
        break;
    }
}

/* One poll's events, each button event in its turn; any event ends the DONE screen and does nothing else. */
static void handle_events(uint8_t events)
{
    notice[0] = '\0';
    if (state == UI_DONE) {
        state = UI_IDLE;
        return;
    }
    for (uint8_t bit = 1; bit <= BUTTON_B_LONG; bit = (uint8_t)(bit << 1)) {
        if ((events & bit) != 0) {
            press(bit);
        }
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
            char reason[LINE_LEN];

            put_str(put_int(put_str(reason, "Step "), (int32_t)run.idx + 1), " too slow");
            stop_run(reason);
        } else if (st == PROFILE_FINISHED) {
            regulator_stop();
            run_s = (now - run_start_ms) / 1000u;
            state = UI_DONE;
            log_printf("run done\n");
            runlog_end();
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
        stop_run(fault_text[fault]);
    }
}

static void sound_beeps(void)
{
    for (uint8_t n = run.beeps; n != 0; n--) {
        iwdg_kick();
        beep();
        delay_ms(100);
    }
    run.beeps = 0;
}

/* Read the module and the sensors; a run does not outlive its module. */
static void read_sensors(void)
{
    module_detect(&sensed.m);

    sensed.pa2 = adc_read_avg5(ADC_CH_PA2);
    sensed.pa3 = adc_read_avg5(ADC_CH_PA3);
    sensed.pc3 = adc_read_avg5(ADC_CH_PC3);
    sensed.pc5 = adc_read_avg5(ADC_CH_PC5);
    sensed.pb0 = adc_read_avg5(ADC_CH_PB0);
    sensed.mcu_c = adc_mcu_temp_c();
    sensed.ntc_dc = module_ntc_dc(sensed.pa3);
    sensed.plate_dc = module_plate_dc(sensed.m.subtype, sensed.pc5, sensed.ntc_dc);
    sensed.source = heater_source();
    sensed.vin_mv = heater_vin_mv();

    clamp_hold();
    if (state == UI_RUNNING && !module_same(&sensed.m, &run_module)) {
        stop_run(sensed.m.cls == MODULE_NONE ? "Module lost" : "Module changed");
    }
}

/* What line 3 calls a step that is past its planned time, by enum profile_phase. */
static const char *const phase_text[] = {
    [PROFILE_PHASE_REACH] = "Reach ", [PROFILE_PHASE_SETTLE] = "Settle ", [PROFILE_PHASE_HOLD] = "Hold ",
};

/* Line 3 then: the target and the seconds left of the limit, the settle or the hold. */
static void put_phase(char *line, uint8_t phase)
{
    char *p = put_str(put_int(put_str(line, phase_text[phase]), run.prof->step[run.idx].target_dc / 10), "C ");

    put_str(put_int(p, (int32_t)((run.left_ms + 999u) / 1000u)), "s");
}

/* The six lines, as the screen shows them. */
static void compose(char lines[LINES][LINE_LEN])
{
    char *p;
    uint32_t elapsed_s = state == UI_DONE ? run_s : (ticks_ms - run_start_ms) / 1000u;
    const struct disk_file *f = disk_count() != 0 ? disk_file(selected) : NULL;

    if (sensed.m.cls == MODULE_PLATE && sensed.m.name_valid) {
        p = put_name(put_str(lines[0], "Plate "), sensed.m.name, 16);
        put_str(put_int(put_str(p, " ("), sensed.m.subtype), ")");
    } else if (sensed.m.cls == MODULE_PLATE) {
        put_str(lines[0], "Plate, EEPROM CRC bad");
    } else if (sensed.m.cls != MODULE_NONE) {
        put_str(put_str(lines[0], "Adapter "), module_adapter_name(sensed.m.cls));
    } else {
        put_str(lines[0], "No module");
    }

    if (sensed.m.cls == MODULE_PLATE) {
        p = put_tenths(put_str(lines[1], "Temp "), sensed.plate_dc);
        put_str(put_tenths(put_str(p, "C NTC "), sensed.ntc_dc), "C");
    } else {
        put_str(lines[1], "Temp -");           /* PA3 is the adapter's id voltage, not an NTC */
    }

    if (mode == UI_HOLD) {
        put_str(put_int(put_str(lines[2], "Hold "), hold_dc / 10), "C");
    } else {
        /* Once started, the profile is the copy in RAM: a rescan may have changed the list under it. */
        const char *name = state != UI_IDLE ? run_name : f == NULL ? "-" : f->title[0] != '\0' ? f->title : f->name;

        put_name(put_str(lines[2], "Prof: "), name, 20);
    }

    if (notice[0] != '\0') {
        put_str(lines[3], notice);
    } else if (state == UI_DONE) {
        put_time(put_str(lines[3], "Done "), elapsed_s);
    } else if (state == UI_RUNNING && mode == UI_PROFILE && setpoint_dc == PROFILE_SETPOINT_OFF) {
        put_str(put_int(put_str(lines[3], "Wait <= "), run.prof->step[run.idx].target_dc / 10), "C");
    } else if (profile_running() && run.phase != PROFILE_PHASE_MOVE) {
        put_phase(lines[3], run.phase);
    } else if (state == UI_RUNNING) {
        p = put_time(put_str(lines[3], "Run "), elapsed_s);
        put_str(put_int(put_str(p, " set "), (mode == UI_HOLD ? hold_dc : setpoint_dc) / 10), "C");
    } else if (mode == UI_HOLD) {
        put_str(lines[3], "Ready");
    } else if (f == NULL) {
        put_str(lines[3], "No files");
    } else if (!f->valid) {
        p = put_str(lines[3], "Bad file");
        if (f->err_line != 0) {
            put_int(put_str(p, ", line "), f->err_line);
        }
    } else {
        p = put_int(put_str(lines[3], "File "), (int32_t)selected + 1);
        put_int(put_str(p, "/"), (int32_t)disk_count());
    }

    if (profile_running()) {
        p = put_int(put_str(lines[4], "Step "), run.idx < run.prof->n_steps ? run.idx + 1 : run.prof->n_steps);
        p = put_int(put_str(p, "/"), run.prof->n_steps);
        p = put_str(put_int(put_str(p, " fan "), fan_applied), "%");
        put_str(put_int(put_str(p, " heat "), regulator_output_pct()), "%");
    } else if (state == UI_RUNNING) {
        p = put_str(put_int(put_str(lines[4], "Fan "), fan_applied), "% heat ");
        put_str(put_int(p, regulator_output_pct()), "%");
    } else {
        p = put_str(put_int(put_str(lines[4], "Fan "), fan_applied), "% VIN ");
        put_str(put_int(p, (int32_t)sensed.vin_mv), "mV");
    }

    if (state == UI_DONE) {
        put_str(lines[5], "Any button: back");
    } else if (state == UI_RUNNING) {
        put_str(lines[5], mode == UI_HOLD ? "A-5 B+5 hB:stop" : "hB:stop");
    } else {
        put_str(lines[5], mode == UI_HOLD ? "A-5 B+5 hA:mode hB:run" : "A< B> hA:mode hB:run");
    }
}

static bool same_text(const char *a, const char *b)
{
    while (*a == *b && *a != '\0') {
        a++;
        b++;
    }
    return *a == *b;
}

/* Put the six lines on the screen and, when they differ from the last ones logged, into the log. */
static void redraw(void)
{
    char lines[LINES][LINE_LEN];
    char joined[sizeof logged];
    char *p = joined;

    compose(lines);
    for (unsigned i = 0; i < LINES; i++) {
        lcd_text_line(i * 12u, &font_ter12b, lines[i], i == 0 ? LCD_YELLOW : i >= 4u ? LCD_CYAN : LCD_WHITE, LCD_BLACK);
        p = put_str(i == 0 ? p : put_str(p, " | "), lines[i]);
    }
    if (!same_text(joined, logged)) {
        log_printf("%lu s: %s\n", ticks_ms / 1000u, joined);
        put_str(logged, joined);
    }
}

static void log_sensors(void)
{
    static const char *const source_names[] = { [SOURCE_NONE] = "none", [SOURCE_DC] = "DC", [SOURCE_USB] = "USB-C" };
    int16_t xyz[3];

    log_printf("sensors: VIN %lu mV %s, MCU %d C, PA2 %u PA3 %u PC3 %u PC5 %u PB0 %u\n", (unsigned long)sensed.vin_mv,
               source_names[sensed.source], (int)sensed.mcu_c, sensed.pa2, sensed.pa3, sensed.pc3, sensed.pc5, sensed.pb0);
    if (tilt_read(xyz)) {
        log_printf("tilt: x %d y %d z %d\n", xyz[0], xyz[1], xyz[2]);
    } else {
        log_printf("tilt: no answer\n");
    }
}


/* The waits of the display and module drivers do the USB work that needs SPI1: the display is between transfers. */
void board_idle(void)
{
    usb_work();
    msc_work();
}

uint32_t board_ms(void)
{
    return ticks_ms;
}

int main(void)
{
    uint32_t next_report_ms = 0, next_sensor_log_ms = 0;
    uint32_t blocks_seen = 0, last_write_ms = 0;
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
    tilt_init();
    module_init();
    led_init();
    fan_init(ticks_ms);
    buttons_init();
    log_printf("init: panel rev %u, adc offset %d\n", lcd_panel_rev(), adc_offset());
    disk_scan();
    iwdg_kick();
    usb_init(&usb_config);
    usb_irq_enable();
    for (;;) {
        uint8_t events = buttons_take();
        enum ui_state state_before = state;
        bool redraw_now = events != 0;

        iwdg_kick();
        usb_work();
        msc_work();
        if (events != 0) {
            handle_events(events);
        }
        if (msc_blocks_written() != blocks_seen) {
            blocks_seen = msc_blocks_written();
            last_write_ms = ticks_ms;
            rescan = true;
        }
        /* The host may write the volume only out of a run: for the length of one the plate owns it, and the one
         * place that is sure never to leave that the wrong way round is here, every pass. */
        msc_allow_writes(state != UI_RUNNING);
        if (write_refused) {
            write_refused = false;
            log_printf("disk: write refused, a run is going\n");
        }
        /* The volume's FAT and directory change here, where nothing heats. */
        if (state != UI_RUNNING && disk_put_work()) {
            last_write_ms = ticks_ms;
            rescan = true;
        }
        if (state != UI_RUNNING && format_wanted) {
            format_wanted = false;
            if (disk_format()) {
                last_write_ms = ticks_ms;
                rescan = true;
            }
        }
        if (rescan && ticks_ms - last_write_ms >= DISK_SETTLE_MS) {
            rescan = false;
            disk_scan();
            if (selected >= disk_count()) {
                selected = disk_count() != 0 ? disk_count() - 1u : 0;
            }
            redraw_now = true;
        }
        if ((int32_t)(ticks_ms - next_report_ms) >= 0) {
            read_sensors();
            next_report_ms += REPORT_PERIOD_MS;
            redraw_now = true;
            if ((int32_t)(ticks_ms - next_sensor_log_ms) >= 0) {
                log_sensors();
                next_sensor_log_ms += SENSOR_LOG_MS;
            }
        }
        run_profile();
        drive_heater();
        update_outputs();
        sound_beeps();
        if (redraw_now || state != state_before) {
            redraw();
        }
        /* Last, so the lines this pass logged are in the file before the next one starts. */
        if (state == UI_RUNNING) {
            runlog_poll();
        }
    }
}
