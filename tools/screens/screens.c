/*
 * The plate's screen on this computer: make screens.
 *
 * This builds fw/app/lcd.c and fw/app/fonts.c, the drawing code and the fonts of the firmware itself, for this
 * computer instead of the CH32F208, and puts a stub panel under them: spi1_xfer() below reads the ST7735 command
 * stream lcd.c writes -- CASET, RASET, RAMWR and the pixels -- and paints it into a 160 x 80 picture, which goes out
 * as a .ppm that tools/screens/png.py turns into a .png. So the pixels in the picture are the pixels the plate would
 * push to its panel: the only thing not shared with the firmware is the stub, and the only thing it leaves out is
 * lcd_init(), which belongs to the MCU and the glass (the window offsets it reads from the factory block are 0 here,
 * which is why the picture starts at the panel's first visible pixel).
 *
 * The screens are not drawn here: fw/app/screen.c draws them, the firmware's own screen module, and this harness
 * only fills the structure of fw/app/screen.h for every screen of docs/UI.md 5 and says what each one costs. A run
 * needs two curves to draw (docs/UI.md 4), so the program below is simulated: the plan of its steps and a plate
 * answering that plan with a lag, which is the data the application will hand over on the plate.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "chart.h"
#include "lcd.h"
#include "profile.h"
#include "screen.h"
#include "board.h"
#include "spi.h"

/* profile.c logs what it parses and chart.c asks it; a picture needs none of that. */
void log_printf(const char *fmt, ...)
{
    (void)fmt;
}

/* ---- the MCU the drawing code thinks it is talking to -------------------------------------------- */

static GPIO_TypeDef porta, portb, portd;
static TIM_TypeDef tim1;
static RCC_TypeDef rcc;
static IWDG_TypeDef iwdg;

GPIO_TypeDef *const GPIOA = &porta;
GPIO_TypeDef *const GPIOB = &portb;
GPIO_TypeDef *const GPIOD = &portd;
TIM_TypeDef *const TIM1 = &tim1;
RCC_TypeDef *const RCC = &rcc;
IWDG_TypeDef *const IWDG = &iwdg;

void gpio_cfg(GPIO_TypeDef *port, unsigned pin, uint32_t mode)
{
    (void)port;
    (void)pin;
    (void)mode;
}

void delay_ms(uint32_t ms)
{
    (void)ms;
}

void delay_us(uint32_t us)
{
    (void)us;
}

/* On the plate this does the USB work between bands; here it counts how many bands a screen takes. */
static unsigned bands;

void board_idle(void)
{
    bands++;
}

/* ---- the panel ---------------------------------------------------------------------------------- */

#define ST_CASET            0x2Au
#define ST_RASET            0x2Bu
#define ST_RAMWR            0x2Cu
#define PIN_DC              5                       /* PD5, as lcd.c drives it */

static uint8_t fb[LCD_HEIGHT][LCD_WIDTH][3];        /* what the panel shows, 8 bits a channel */
static unsigned bytes;                              /* every byte lcd.c puts on SPI1, commands included */

/*
 * The level of D/C: board.h's gpio_set() and gpio_clear() leave their bit in BSHR and BCR of the stub port, and
 * between two transfers lcd.c writes only one of the two, so reading them and wiping them tells the level apart.
 */
static int dc_level(void)
{
    static int dc;

    if (portd.BCR & (1u << PIN_DC)) {
        dc = 0;
    }
    if (portd.BSHR & (1u << PIN_DC)) {
        dc = 1;
    }
    portd.BCR = portd.BSHR = 0;
    return dc;
}

uint8_t spi1_xfer(uint8_t out)
{
    static uint8_t cmd, param[4];
    static unsigned n;                              /* parameter bytes of this command so far */
    static unsigned x0, x1, y0, y1, x, y;
    static uint16_t pixel;

    bytes++;
    if (!dc_level()) {
        cmd = out;
        n = 0;
        if (cmd == ST_RAMWR) {                      /* the pixels start at the top left of the window */
            x = x0;
            y = y0;
        }
        return 0;
    }
    if (cmd == ST_CASET || cmd == ST_RASET) {
        if (n < sizeof param) {
            param[n++] = out;
        }
        if (n == sizeof param) {                    /* start high, start low, end high, end low */
            unsigned a = (unsigned)param[0] << 8 | param[1];
            unsigned b = (unsigned)param[2] << 8 | param[3];

            if (cmd == ST_CASET) {
                x0 = x = a;
                x1 = b;
            } else {
                y0 = y = a;
                y1 = b;
            }
        }
        return 0;
    }
    if (cmd != ST_RAMWR) {
        return 0;                                   /* an init command: the panel's own setup, nothing to paint */
    }

    pixel = (uint16_t)(pixel << 8 | out);
    if (++n % 2u != 0u) {
        return 0;                                   /* the low byte of this pixel is still to come */
    }
    if (x < LCD_WIDTH && y < LCD_HEIGHT) {          /* RGB565 out to the eight bits a channel of the picture */
        unsigned r = pixel >> 11, g = (pixel >> 5) & 0x3Fu, b = pixel & 0x1Fu;

        fb[y][x][0] = (uint8_t)(r * 255u / 31u);
        fb[y][x][1] = (uint8_t)(g * 255u / 63u);
        fb[y][x][2] = (uint8_t)(b * 255u / 31u);
    }
    if (++x > x1) {                                 /* the window wraps at its edges, as the ST7735 does */
        x = x0;
        if (++y > y1) {
            y = y0;
        }
    }
    return 0;
}

/* ---- the program and the run every screen below shows -------------------------------------------- */

/*
 * The stock reflow program of tools/ui-prototype.html, written as the disk would hold it: profile.c parses this very
 * text and chart.c lays its plan out, so the curves below are the ones the plate itself would draw, on the scales it
 * would choose. One program for every run screen, so the chart, the rows of steps and the summary agree.
 */
static const char reflow_gcode[] =
    "P001 Stock reflow\n"
    "K203 S150 M1\n"                                /* up to 150 C in a minute */
    "K107 S165 M1\n"                                /* 165 C, held a minute */
    "K203 S235 C20\n"                               /* up to the peak */
    "K107 S235 C45\n"                               /* the peak, held 45 s */
    "K203 S50 C235\n";                              /* back down to 50 C */

#define REFLOW_SECS     420u                        /* the planned time of the whole program */
#define AMBIENT         24                          /* the room, where every run below starts */
#define AMBIENT_DC      (AMBIENT * 10)
#define MANUAL_SET      100
#define MANUAL_RAISED   140             /* where manual_long takes the setpoint half way through */
#define MIN_DC          500                         /* the setpoint limits of a plate, as fw/app/main.c has them */
#define PLATE_MAX_DC    3500

static struct profile prof;
static struct plan pl;
static char summary[SCREEN_BAR_CHARS + 1u];

/*
 * The plate answering the plan: it climbs no faster than a degree and a half a second and loses heat to the room, so
 * the measured line lags the plan where the plan climbs hardest, which is what the chart is for. The setpoint it
 * chases is read out of the plan chart.c laid out, and every second goes into chart_sample() on an invented clock,
 * one a second, as the plate feeds it. Returns where the plate ends up, in 0.1 C.
 */
static void run_span(unsigned from_s, unsigned to_s, double *t)
{
    double t_c = *t;

    for (unsigned sec = from_s; sec < to_s; sec++) {
        const struct screen_chart *c = chart_data();
        unsigned col = sec / chart_seconds_a_column();
        int sp;
        double loss = 0.0015 * (t_c - AMBIENT);
        double rate = 1.5 * (1.0 - (t_c - AMBIENT) / 600.0);
        double p = 0;

        /* Past the width the plan has nothing more to say; chart.c has rescaled long before a run gets there. */
        col = col < SCREEN_CHART_COLS ? col : SCREEN_CHART_COLS - 1u;
        sp = c->plan[col] == SCREEN_PLAN_NONE ? -1 : c->plan[col];
        if (sp > 0) {
            p = 0.6 * ((double)sp - t_c) + loss;
            p = p < 0 ? 0 : (p > rate + loss ? rate + loss : p);
        }
        t_c += p - loss;
        chart_sample((int16_t)(t_c * 10.0 + 0.5), sec * 1000u);
    }
    *t = t_c;
}

/* The same from the first second, for a chart that needs no setpoint changed half way. */
static int run_seconds(unsigned secs)
{
    double t_c = AMBIENT;

    run_span(0, secs, &t_c);
    return (int)(t_c * 10.0 + 0.5);
}

/* The program's chart: the plan of the whole run from the first second, and secs of the plate answering it. */
static int chart_of_program(unsigned secs)
{
    chart_start_profile(&prof, &pl, AMBIENT_DC, 0);
    return run_seconds(secs);
}

/* Manual heating has no plan: the dotted line is the setpoint across the whole width (docs/UI.md 4). */
static int chart_of_manual(unsigned secs)
{
    chart_start_manual(AMBIENT_DC, MANUAL_SET * 10, 0);
    return run_seconds(secs);
}

/*
 * Manual heating long enough for the ring to wrap, with the setpoint raised on the way: without the raise the plate
 * stands on its setpoint and the measured line covers the dotted one pixel for pixel, so neither the dotted setpoint
 * nor the scrolling would be visible in the picture at all.
 */
static int chart_of_manual_long(unsigned secs, unsigned raise_at)
{
    double t_c = AMBIENT;

    chart_start_manual(AMBIENT_DC, MANUAL_SET * 10, 0);
    run_span(0, raise_at, &t_c);
    chart_manual_set(MANUAL_RAISED * 10);
    run_span(raise_at, secs, &t_c);
    return (int)(t_c * 10.0 + 0.5);
}

/*
 * The rows of docs/UI.md 5: what each step of the program will do, in the words fw/app/main.c writes for this very
 * program -- a row for every G-code line that carries a step, a K107 reading as the hold it is.
 */
static const struct screen_row step_rows[] = {
    { "up to 150C 1:00", false }, { "hold 165C 1:00", false }, { "up to 235C 0:20", false },
    { "hold 235C 0:45", false }, { "cool 50C 3:55", false },
};

#define REFLOW_STEPS    (sizeof step_rows / sizeof step_rows[0])

/* The home list: manual heating, the programs of the disk, the last of which did not parse, then the settings. */
static const struct screen_row list_rows[] = {
    { "Manual heating", false }, { "Stock reflow", false }, { "Lead-free 245C", false },
    { "Dry 80C 20min", false }, { "rework_v2.gcode", true }, { "Settings", false },
};

#define LIST_ROWS       (sizeof list_rows / sizeof list_rows[0])

/* The home list of a disk with no program on it. */
static const struct screen_row list_rows_empty[] = { { "Manual heating", false }, { "Settings", false } };

/*
 * The settings screen as main.c builds it: the six values with the defaults of fw/app/settings.c, each row the
 * "name: value" main.c writes, then the row that enters the disk mode, which has no value.
 */
static const struct screen_row settings_rows[] = {
    { "Backlight: 7", false }, { "Beep: on", false }, { "DC power: 90 W", false },
    { "PD power: 0 W", false }, { "Tip offset: 0.0 C", false }, { "Tilt: on", false },
    { "USB disk", false },
};

#define SETTINGS_ROWS   (sizeof settings_rows / sizeof settings_rows[0])

/* The choice before manual heating as main.c builds it: the four presets of fw/app/settings.c, then the two entries. */
static const struct screen_row pick_rows[] = {
    { "100C", false }, { "150C", false }, { "215C", false }, { "245C", false },
    { "Set by hand", false }, { "Edit presets", false },
};

#define PICK_ROWS       (sizeof pick_rows / sizeof pick_rows[0])
#define REFLOW_FULL     "Stock reflow for 1.6mm PCB"

/*
 * Parse the program and work its plan out once, as the list does when the selection lands on it: the summary below
 * is then written from the numbers the plate would show, not from numbers typed in here.
 */
static int read_program(void)
{
    if (!profile_parse(reflow_gcode, sizeof reflow_gcode - 1u, &prof)) {
        fprintf(stderr, "screens: the program does not parse, line %u\n", prof.err_line);
        return 1;
    }
    chart_plan_of(&pl, &prof, AMBIENT_DC, MIN_DC, PLATE_MAX_DC);
    if (pl.rows != REFLOW_STEPS || pl.total_ms != REFLOW_SECS * 1000u) {
        fprintf(stderr, "screens: the program is %u rows of %u ms, not %u rows of %u ms\n", pl.rows,
                (unsigned)pl.total_ms, (unsigned)REFLOW_STEPS, REFLOW_SECS * 1000u);
        return 1;
    }
    snprintf(summary, sizeof summary, "%u steps, %dC, %u min", pl.rows, (pl.peak_dc + 5) / 10,
             ((unsigned)pl.total_ms / 1000u + 30u) / 60u);
    return 0;
}

/* ---- the screens of docs/UI.md 5 ---------------------------------------------------------------- */

/* "Температура вручную, готова": the first row of the list, opened by a hold of the left button. */
static void manual_ready(void)
{
    struct screen s = {
        .id = SCREEN_MANUAL, .can_start = true,
        .title = "Manual heating", .title_right = "BS50_1", .title_color = LCD_YELLOW,
        .msg = "Ready to heat", .msg_color = LCD_WHITE,
        .plate_known = true, .plate_dc = 240, .set_dc = MANUAL_SET * 10,
        .power_shown = true, .power_w = 0, .power_max_w = 90,
    };

    screen_draw(&s);
}

/* "Температура вручную, греет": a minute into the heating, the setpoint dotted across the chart. */
static void manual_heating(void)
{
    struct screen s = {
        .id = SCREEN_MANUAL, .running = true,
        .title = "Manual heating", .title_right = "BS50_1", .title_color = LCD_YELLOW,
        .msg = "Heating to 100C", .msg_right = "for 1 min", .msg_color = LCD_WHITE,
        .plate_known = true, .set_dc = MANUAL_SET * 10,
        .power_shown = true, .power_w = 76, .power_max_w = 90,
    };

    s.plate_dc = (int16_t)chart_of_manual(60u);
    s.chart = chart_data();
    screen_draw(&s);
}

/* "Температура вручную, плиты нет": nothing to measure, and no start to offer. */
static void manual_no_plate(void)
{
    struct screen s = {
        .id = SCREEN_MANUAL,
        .title = "Manual heating", .title_color = LCD_YELLOW,
        .msg = "Put a plate on to start", .msg_color = LCD_WHITE,
        .power_shown = true, .power_w = 0, .power_max_w = 90,
        .set_dc = MANUAL_SET * 10,
    };

    screen_draw(&s);
}

/* "Температура вручную, надет паяльник": an iron reads its tip and heats to 300 C, its class capping the watts. */
static void manual_iron(void)
{
    struct screen s = {
        .id = SCREEN_MANUAL, .can_start = true,
        .title = "Manual heating", .title_right = "SA210", .title_color = LCD_YELLOW,
        .msg = "Ready to heat", .msg_color = LCD_WHITE,
        .plate_known = true, .plate_dc = 251, .set_dc = 3000,
        .power_shown = true, .power_w = 0, .power_max_w = 60,
    };

    screen_draw(&s);
}

/* "Список: дом": the second row selected, its full name in the title and its summary below. */
static void list_home(void)
{
    struct screen s = {
        .id = SCREEN_LIST, .can_start = true,
        .title = REFLOW_FULL, .title_color = LCD_YELLOW,
        .msg = summary, .msg_color = LCD_WHITE,
        .rows = list_rows, .n_rows = LIST_ROWS, .view = 0, .sel = 1,
    };

    screen_draw(&s);
}

/* "Список: выбрана температура вручную": the right hold opens the choice, nothing starts from this row. */
static void list_manual(void)
{
    struct screen s = {
        .id = SCREEN_LIST,
        .title = "Manual heating", .title_color = LCD_YELLOW,
        .msg = "Pick a temperature", .msg_color = LCD_WHITE,
        .rows = list_rows, .n_rows = LIST_ROWS, .view = 0, .sel = 0,
    };

    screen_draw(&s);
}

/* "Список: программ на диске нет": the manual row and the settings are always there. */
static void list_empty(void)
{
    struct screen s = {
        .id = SCREEN_LIST,
        .title = "Manual heating", .title_color = LCD_YELLOW,
        .msg = "USB disk is in settings", .msg_color = LCD_WHITE,
        .rows = list_rows_empty, .n_rows = 2, .view = 0, .sel = 0,
    };

    screen_draw(&s);
}

/* "Список: выбраны настройки": the last row, the gear on the hold of the left button, no start and no message. */
static void list_settings(void)
{
    struct screen s = {
        .id = SCREEN_LIST,
        .title = "Settings", .title_color = LCD_YELLOW,
        .msg = "", .msg_color = LCD_WHITE,
        .rows = list_rows, .n_rows = LIST_ROWS, .view = LIST_ROWS - SCREEN_ROWS_SEEN, .sel = LIST_ROWS - 1,
    };

    screen_draw(&s);
}

/* "Настройки": the second row selected, nothing open. */
static void settings_list(void)
{
    struct screen s = {
        .id = SCREEN_SETTINGS,
        .title = "Settings", .title_color = LCD_YELLOW,
        .msg = "", .msg_color = LCD_WHITE,
        .rows = settings_rows, .n_rows = SETTINGS_ROWS, .view = 0, .sel = 1,
    };

    screen_draw(&s);
}

/* "Настройки: правка": the same row open, the taps change it. */
static void settings_edit(void)
{
    struct screen s = {
        .id = SCREEN_SETTINGS, .editing = true,
        .title = "Settings", .title_color = LCD_YELLOW,
        .msg = "Right keeps, left undoes", .msg_color = LCD_WHITE,
        .rows = settings_rows, .n_rows = SETTINGS_ROWS, .view = 0, .sel = 1,
    };

    screen_draw(&s);
}

/* "Настройки: выбран «USB disk»": the last row, which starts the disk mode, so the hold of the right button is start. */
static void settings_disk_row(void)
{
    struct screen s = {
        .id = SCREEN_SETTINGS, .action = true,
        .title = "Settings", .title_color = LCD_YELLOW,
        .msg = "", .msg_color = LCD_WHITE,
        .rows = settings_rows, .n_rows = SETTINGS_ROWS, .view = SETTINGS_ROWS - SCREEN_ROWS_SEEN,
        .sel = SETTINGS_ROWS - 1,
    };

    screen_draw(&s);
}

/* "Режим диска": only the two bars, and the way back on the hold of the left button. */
static void disk(void)
{
    struct screen s = {
        .id = SCREEN_DISK,
        .title = "USB disk", .title_color = LCD_YELLOW,
        .msg = "The computer has the disk", .msg_color = LCD_WHITE,
        .sel = -1,
    };

    screen_draw(&s);
}

/* "Программа: её шаги": what it will do, a row a step, nothing selected. */
static void program_steps(void)
{
    struct screen s = {
        .id = SCREEN_STEPS, .can_start = true,
        .title = REFLOW_FULL, .title_color = LCD_YELLOW,
        .msg = summary, .msg_color = LCD_WHITE,
        .rows = step_rows, .n_rows = REFLOW_STEPS, .view = 0, .sel = -1,
    };

    screen_draw(&s);
}

/* "Программа работает": the fourth step of five, the plan dotted over the whole width, the plate white over it. */
static void program_run(void)
{
    struct screen s = {
        .id = SCREEN_RUN, .running = true,
        .title = "Stock reflow", .title_right = "4/5", .title_color = LCD_YELLOW,
        .msg = "Holding, 42 s", .msg_right = "4 min left", .msg_color = LCD_WHITE,
        .plate_known = true,
        .power_shown = true, .power_w = 61, .power_max_w = 90, .power_from_usb = true,
    };

    s.plate_dc = (int16_t)chart_of_program(170u);
    s.chart = chart_data();
    screen_draw(&s);
}

/* "Программа работает, смотрим её шаги": the same run, its steps, the running one inverted. */
static void program_run_steps(void)
{
    struct screen s = {
        .id = SCREEN_STEPS, .running = true,
        .title = "Stock reflow", .title_right = "4/5", .title_color = LCD_YELLOW,
        .msg = "Holding, 42 s", .msg_right = "4 min left", .msg_color = LCD_WHITE,
        .rows = step_rows, .n_rows = REFLOW_STEPS, .view = 0, .sel = 3,
    };

    screen_draw(&s);
}

/* "Программа кончилась": a green title, the whole chart, and a plate that is still cooling. */
static void program_done(void)
{
    struct screen s = {
        .id = SCREEN_END,
        .title = "Stock reflow is done", .title_color = LCD_GREEN,
        .msg = "Took 7 min", .msg_color = LCD_GREEN,
        .plate_known = true,
    };

    s.plate_dc = (int16_t)chart_of_program(REFLOW_SECS);
    s.chart = chart_data();
    screen_draw(&s);
}

/* "Нагрев остановлен": a red title, what to do about it, and the chart frozen where the run stopped. */
static void program_stopped(void)
{
    struct screen s = {
        .id = SCREEN_END,
        .title = "Lost the plate", .title_color = LCD_RED,
        .msg = "Check it is seated", .msg_color = LCD_RED,
        .plate_known = true,
    };

    s.plate_dc = (int16_t)chart_of_program(102u);
    s.chart = chart_data();
    screen_draw(&s);
}

/*
 * Not a screen of docs/UI.md 5 but the same run screen carried past the reserve columns of docs/UI.md 4: the run has
 * eaten them, so chart.c has doubled the seconds a column and thinned both curves, and the whole plan is still in
 * view. Nothing else draws that, and it is the one moment the picture jumps.
 */
static void program_slow(void)
{
    struct screen s = {
        .id = SCREEN_RUN, .running = true,
        .title = "Stock reflow", .title_right = "5/5", .title_color = LCD_YELLOW,
        .msg = "Cooling to 50C", .msg_right = 0, .msg_color = LCD_WHITE,
        .plate_known = true,
        .power_shown = true, .power_w = 0, .power_max_w = 90,
    };

    s.plate_dc = (int16_t)chart_of_program(700u);
    s.chart = chart_data();
    screen_draw(&s);
}

/*
 * The same for manual heating, which has no planned end: once the ring is full it wraps, a column a sample, and the
 * chart scrolls instead of rescaling (docs/UI.md 4). Here it has wrapped twice, and the setpoint was raised 400 s
 * before the picture, so the dotted setpoint, the step the plate made to catch it and the scrolling are all in view.
 */
static void manual_long(void)
{
    struct screen s = {
        .id = SCREEN_MANUAL, .running = true,
        .title = "Manual heating", .title_right = "BS50_1", .title_color = LCD_YELLOW,
        .msg = "At temperature", .msg_right = "for 25 min", .msg_color = LCD_GREEN,
        .plate_known = true, .set_dc = MANUAL_RAISED * 10,
        .power_shown = true, .power_w = 24, .power_max_w = 90, .power_from_usb = true,
    };

    s.plate_dc = (int16_t)chart_of_manual_long(1500u, 1100u);
    s.chart = chart_data();
    screen_draw(&s);
}

/* "Старт отклонён": the screen the start was asked from, start still offered, the reason in red. */
static void start_refused(void)
{
    struct screen s = {
        .id = SCREEN_MANUAL, .can_start = true,
        .title = "Manual heating", .title_right = "BS50_1", .title_color = LCD_YELLOW,
        .msg = "No plate contact", .msg_color = LCD_RED,
        .plate_known = true, .plate_dc = 240, .set_dc = 1500,
        .power_shown = true, .power_w = 0, .power_max_w = 90,
    };

    screen_draw(&s);
}

/* Not a screen: every glyph of the big font (docs/UI.md 2), to be looked at next to ter-u32b.bdf. */
static void sheet_big_font(void)
{
    lcd_text_at(0, 0, LCD_WIDTH, 32u, &font_ter32b, "0123456789", LCD_WHITE, LCD_BLACK);
    lcd_text_at(0, 40u, LCD_WIDTH, 32u, &font_ter32b, "-1.5 24", LCD_RED, LCD_BLACK);
}

/* ---- output ------------------------------------------------------------------------------------- */

static int write_ppm(const char *dir, const char *name)
{
    char path[512];
    FILE *f;

    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    f = fopen(path, "wb");
    if (f == NULL) {
        fprintf(stderr, "screens: cannot write %s\n", path);
        return 1;
    }
    fprintf(f, "P6\n%u %u\n255\n", (unsigned)LCD_WIDTH, (unsigned)LCD_HEIGHT);
    fwrite(fb, sizeof fb, 1, f);
    fclose(f);
    printf("%-22s %6u bytes on SPI1 in %3u bands\n", name, bytes, bands);
    return 0;
}

/* The screen is black when the plate has drawn its zones, as lcd_init() leaves it before the first one. */
static void blank(void)
{
    memset(fb, 0, sizeof fb);
    bytes = bands = 0;
}

/* "Выбор температуры": a preset selected, the right hold heats to it. */
static void pick_preset(void)
{
    struct screen s = {
        .id = SCREEN_PICK, .can_start = true,
        .title = "Manual heating", .title_color = LCD_YELLOW,
        .msg = "Right heats to 215C", .msg_color = LCD_WHITE,
        .rows = pick_rows, .n_rows = PICK_ROWS, .view = 0, .sel = 2,
    };

    screen_draw(&s);
}

/* "Выбор температуры: вручную": the row before the last, the hold of the right button opens the setpoint. */
static void pick_hand(void)
{
    struct screen s = {
        .id = SCREEN_PICK,
        .title = "Manual heating", .title_color = LCD_YELLOW,
        .msg = "Right sets it with buttons", .msg_color = LCD_WHITE,
        .rows = pick_rows, .n_rows = PICK_ROWS, .view = PICK_ROWS - SCREEN_ROWS_SEEN, .sel = PICK_ROWS - 2,
    };

    screen_draw(&s);
}

/* "Выбор температуры: правка": the last row, the hold of the right button opens the presets. */
static void pick_edit(void)
{
    struct screen s = {
        .id = SCREEN_PICK,
        .title = "Manual heating", .title_color = LCD_YELLOW,
        .msg = "Right opens them to edit", .msg_color = LCD_WHITE,
        .rows = pick_rows, .n_rows = PICK_ROWS, .view = PICK_ROWS - SCREEN_ROWS_SEEN, .sel = PICK_ROWS - 1,
    };

    screen_draw(&s);
}

/* "Выбор температуры: нагрев невозможен": the reason instead of the hint, and no start. */
static void pick_blocked(void)
{
    struct screen s = {
        .id = SCREEN_PICK,
        .title = "Manual heating", .title_color = LCD_YELLOW,
        .msg = "Put a plate on to start", .msg_color = LCD_WHITE,
        .rows = pick_rows, .n_rows = PICK_ROWS, .view = 0, .sel = 2,
    };

    screen_draw(&s);
}

/* "Предустановки": the third one selected, nothing open. */
static void presets_list(void)
{
    struct screen s = {
        .id = SCREEN_PRESETS,
        .title = "Presets", .title_color = LCD_YELLOW,
        .msg = "", .msg_color = LCD_WHITE,
        .rows = pick_rows, .n_rows = PICK_ROWS - 2u, .view = 0, .sel = 2,
    };

    screen_draw(&s);
}

/* "Предустановки: правка": the same row open, the taps change it. */
static void presets_edit(void)
{
    struct screen s = {
        .id = SCREEN_PRESETS, .editing = true,
        .title = "Presets", .title_color = LCD_YELLOW,
        .msg = "Right keeps, left undoes", .msg_color = LCD_WHITE,
        .rows = pick_rows, .n_rows = PICK_ROWS - 2u, .view = 0, .sel = 2,
    };

    screen_draw(&s);
}

static const struct picture {
    const char *name;
    void (*draw)(void);
} pictures[] = {
    { "manual_ready", manual_ready },
    { "manual_heating", manual_heating },
    { "manual_no_plate", manual_no_plate },
    { "manual_iron", manual_iron },
    { "list_home", list_home },
    { "list_manual", list_manual },
    { "list_empty", list_empty },
    { "list_settings", list_settings },
    { "settings_list", settings_list },
    { "settings_edit", settings_edit },
    { "settings_disk_row", settings_disk_row },
    { "pick_preset", pick_preset },
    { "pick_hand", pick_hand },
    { "pick_edit", pick_edit },
    { "pick_blocked", pick_blocked },
    { "presets_list", presets_list },
    { "presets_edit", presets_edit },
    { "disk", disk },
    { "program_steps", program_steps },
    { "program_run", program_run },
    { "program_run_steps", program_run_steps },
    { "program_done", program_done },
    { "program_stopped", program_stopped },
    { "start_refused", start_refused },
    { "program_slow", program_slow },
    { "manual_long", manual_long },
    { "big_font", sheet_big_font },
};

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";

    if (read_program() != 0) {
        return 1;
    }
    for (unsigned i = 0; i < sizeof pictures / sizeof pictures[0]; i++) {
        blank();
        pictures[i].draw();
        if (write_ppm(dir, pictures[i].name) != 0) {
            return 1;
        }
    }
    return 0;
}
