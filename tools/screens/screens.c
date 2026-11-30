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

#include "lcd.h"
#include "screen.h"
#include "board.h"
#include "spi.h"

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
 * The stock reflow program of tools/ui-prototype.html, as the disk would hand it over: a ramp is K203, a hold K107.
 * One program for every run screen, so the chart, the rows of steps and the summary agree with each other.
 */
enum step_kind { STEP_RAMP, STEP_HOLD };

struct step {
    enum step_kind kind;
    int target;                                     /* whole degrees */
    int secs;                                       /* the planned time of the step */
};

static const struct step reflow[] = {
    { STEP_RAMP, 150, 60 }, { STEP_HOLD, 165, 60 }, { STEP_RAMP, 235, 20 },
    { STEP_HOLD, 235, 45 }, { STEP_RAMP, 50, 235 },
};

#define REFLOW_STEPS    (sizeof reflow / sizeof reflow[0])
#define REFLOW_SECS     420u                        /* the planned time of the whole program */
#define REFLOW_SPC      6u                          /* seconds a column: 420 / 80, rounded up (docs/UI.md 4) */
#define AMBIENT         24                          /* the room, where every run below starts */
#define MANUAL_SPC      5u                          /* seconds a column of manual heating (docs/UI.md 4) */
#define MANUAL_SET      100

static int16_t plan[SCREEN_CHART_COLS], fact[SCREEN_CHART_COLS];
static struct screen_chart chart;

/* The setpoint the program plans for second t, or -1 once it is over: the plan of docs/UI.md 4. */
static int plan_at(int t)
{
    int from = AMBIENT, t0 = 0;

    for (unsigned i = 0; i < REFLOW_STEPS; i++) {
        if (t <= t0 + reflow[i].secs) {
            if (reflow[i].kind == STEP_RAMP) {
                return from + (reflow[i].target - from) * (t - t0) / reflow[i].secs;
            }
            return reflow[i].target;
        }
        t0 += reflow[i].secs;
        from = reflow[i].target;
    }
    return -1;
}

/*
 * The plate answering a setpoint: it climbs no faster than a degree and a half a second and loses heat to the room,
 * so the measured line lags the plan where the plan climbs hardest, which is what the chart is for. Fills the first
 * cols columns of the chart and returns where the plate ends up, in 0.1 C.
 */
static int run_chart(unsigned spc, unsigned cols, int manual_set)
{
    double t_c = AMBIENT;

    for (unsigned c = 0; c < cols; c++) {
        for (unsigned s = 0; s < spc; s++) {
            int sp = manual_set > 0 ? manual_set : plan_at((int)(c * spc + s));
            double loss = 0.0015 * (t_c - AMBIENT);
            double rate = 1.5 * (1.0 - (t_c - AMBIENT) / 600.0);
            double p = 0;

            if (sp > 0) {
                p = 0.6 * ((double)sp - t_c) + loss;
                p = p < 0 ? 0 : (p > rate + loss ? rate + loss : p);
            }
            t_c += p - loss;
        }
        fact[c] = (int16_t)(t_c + 0.5);
    }
    chart.plan = plan;
    chart.fact = fact;
    chart.fact_n = chart.fact_head = (uint8_t)cols;
    return (int)(t_c * 10.0 + 0.5);
}

/* The program's chart: the plan of the whole run from the first second, and cols columns of the plate answering it. */
static int chart_of_program(unsigned cols)
{
    for (unsigned c = 0; c < SCREEN_CHART_COLS; c++) {
        int v = plan_at((int)(c * REFLOW_SPC));

        plan[c] = v < 0 ? SCREEN_PLAN_NONE : (int16_t)v;
    }
    chart.lo = 20;                                  /* 20 C or the plate at the start, down to a ten */
    chart.hi = 260;                                 /* the peak plus a tenth of the span, up to a ten */
    return run_chart(REFLOW_SPC, cols, 0);
}

/* Manual heating has no plan: the dotted line is the setpoint across the whole width (docs/UI.md 4). */
static int chart_of_manual(unsigned cols)
{
    for (unsigned c = 0; c < SCREEN_CHART_COLS; c++) {
        plan[c] = (int16_t)MANUAL_SET;
    }
    chart.lo = 20;
    chart.hi = MANUAL_SET + 20;
    return run_chart(MANUAL_SPC, cols, MANUAL_SET);
}

/* The rows of docs/UI.md 5: what each step of the program will do, in words, 15 characters of them. */
static struct screen_row step_rows[REFLOW_STEPS];

static void fill_step_rows(void)
{
    static char text[REFLOW_STEPS][SCREEN_ROW_CHARS + 1u];
    int prev = -1000;

    for (unsigned i = 0; i < REFLOW_STEPS; i++) {
        const struct step *st = &reflow[i];
        const char *verb = st->kind == STEP_HOLD ? "hold" : (st->target >= prev ? "up to" : "cool");

        snprintf(text[i], sizeof text[i], "%s %dC %d:%02d", verb, st->target, st->secs / 60, st->secs % 60);
        step_rows[i].text = text[i];
        prev = st->target;
    }
}

/* The home list: manual heating, then the programs of the disk, the last of which did not parse (docs/UI.md 5). */
static const struct screen_row list_rows[] = {
    { "Manual heating", false }, { "Stock reflow", false }, { "Lead-free 245C", false },
    { "Dry 80C 20min", false }, { "rework_v2.gcode", true },
};

#define LIST_ROWS       (sizeof list_rows / sizeof list_rows[0])
#define REFLOW_SUMMARY  "5 steps, up to 235C, 7 min"
#define REFLOW_FULL     "Stock reflow for 1.6mm PCB"

/* ---- the screens of docs/UI.md 5 ---------------------------------------------------------------- */

/* "Температура вручную, готова": the first row of the list, opened by a hold of the left button. */
static void manual_ready(void)
{
    struct screen s = {
        .id = SCREEN_MANUAL, .can_start = true,
        .title = "Manual heating", .title_right = "BS50_1", .title_color = LCD_YELLOW,
        .msg = "Ready to heat", .msg_color = LCD_WHITE,
        .plate_known = true, .plate_dc = 240, .set_dc = MANUAL_SET * 10,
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
        .plate_known = true, .set_dc = MANUAL_SET * 10, .chart = &chart,
    };

    s.plate_dc = (int16_t)chart_of_manual(60u / MANUAL_SPC);
    screen_draw(&s);
}

/* "Температура вручную, плиты нет": nothing to measure, and no start to offer. */
static void manual_no_plate(void)
{
    struct screen s = {
        .id = SCREEN_MANUAL,
        .title = "Manual heating", .title_color = LCD_YELLOW,
        .msg = "Put a plate on to start", .msg_color = LCD_WHITE,
        .set_dc = MANUAL_SET * 10,
    };

    screen_draw(&s);
}

/* "Температура вручную, надет паяльник": a tip whose temperature is not read yet cannot heat. */
static void manual_iron(void)
{
    struct screen s = {
        .id = SCREEN_MANUAL,
        .title = "Manual heating", .title_right = "SA115", .title_color = LCD_YELLOW,
        .msg = "This tip cannot heat yet", .msg_color = LCD_WHITE,
        .set_dc = 3000,
    };

    screen_draw(&s);
}

/* "Список: дом": the second row selected, its full name in the title and its summary below. */
static void list_home(void)
{
    struct screen s = {
        .id = SCREEN_LIST, .can_start = true,
        .title = REFLOW_FULL, .title_color = LCD_YELLOW,
        .msg = REFLOW_SUMMARY, .msg_color = LCD_WHITE,
        .rows = list_rows, .n_rows = LIST_ROWS, .view = 0, .sel = 1,
    };

    screen_draw(&s);
}

/* "Список: выбрана температура вручную": the manual row talks about itself in the same language. */
static void list_manual(void)
{
    struct screen s = {
        .id = SCREEN_LIST, .can_start = true,
        .title = "Manual heating", .title_color = LCD_YELLOW,
        .msg = "Heats to 100C, set by hand", .msg_color = LCD_WHITE,
        .rows = list_rows, .n_rows = LIST_ROWS, .view = 0, .sel = 0,
    };

    screen_draw(&s);
}

/* "Список: программ на диске нет": the manual row is always there, so there is nothing to move through. */
static void list_empty(void)
{
    struct screen s = {
        .id = SCREEN_LIST, .can_start = true,
        .title = "Manual heating", .title_color = LCD_YELLOW,
        .msg = "Copy a .gcode file by USB", .msg_color = LCD_WHITE,
        .rows = list_rows, .n_rows = 1, .view = 0, .sel = 0,
    };

    screen_draw(&s);
}

/* "Программа: её шаги": what it will do, a row a step, nothing selected. */
static void program_steps(void)
{
    struct screen s = {
        .id = SCREEN_STEPS, .can_start = true,
        .title = REFLOW_FULL, .title_color = LCD_YELLOW,
        .msg = REFLOW_SUMMARY, .msg_color = LCD_WHITE,
        .rows = step_rows, .n_rows = REFLOW_STEPS, .view = 0, .sel = -1,
    };

    screen_draw(&s);
}

/* "Программа работает": the fourth step of five, the plan dotted over the whole width, the plate white over it. */
static void program_run(void)
{
    struct screen s = {
        .id = SCREEN_RUN, .running = true,
        .title = "Stock reflow", .title_right = "step 4 of 5", .title_color = LCD_YELLOW,
        .msg = "Holding, 42 s", .msg_right = "7 min left", .msg_color = LCD_WHITE,
        .plate_known = true, .chart = &chart,
    };

    s.plate_dc = (int16_t)chart_of_program(170u / REFLOW_SPC);
    screen_draw(&s);
}

/* "Программа работает, смотрим её шаги": the same run, its steps, the running one inverted. */
static void program_run_steps(void)
{
    struct screen s = {
        .id = SCREEN_STEPS, .running = true,
        .title = "Stock reflow", .title_right = "step 4 of 5", .title_color = LCD_YELLOW,
        .msg = "Holding, 42 s", .msg_right = "7 min left", .msg_color = LCD_WHITE,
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
        .plate_known = true, .chart = &chart,
    };

    s.plate_dc = (int16_t)chart_of_program(REFLOW_SECS / REFLOW_SPC);
    screen_draw(&s);
}

/* "Нагрев остановлен": a red title, what to do about it, and the chart frozen where the run stopped. */
static void program_stopped(void)
{
    struct screen s = {
        .id = SCREEN_END,
        .title = "Lost the plate", .title_color = LCD_RED,
        .msg = "Check it is seated", .msg_color = LCD_RED,
        .plate_known = true, .chart = &chart,
    };

    s.plate_dc = (int16_t)chart_of_program(102u / REFLOW_SPC);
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
    };

    screen_draw(&s);
}

/* Not a screen: every glyph of the big font (docs/UI.md 8), to be looked at next to ter-u32b.bdf. */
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
    { "program_steps", program_steps },
    { "program_run", program_run },
    { "program_run_steps", program_run_steps },
    { "program_done", program_done },
    { "program_stopped", program_stopped },
    { "start_refused", start_refused },
    { "big_font", sheet_big_font },
};

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";

    fill_step_rows();
    for (unsigned i = 0; i < sizeof pictures / sizeof pictures[0]; i++) {
        blank();
        pictures[i].draw();
        if (write_ppm(dir, pictures[i].name) != 0) {
            return 1;
        }
    }
    return 0;
}
