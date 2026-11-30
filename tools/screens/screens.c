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
 * The screens themselves still live in the firmware's future: compose() below draws the one screen of docs/UI.md 5
 * that proves the pipeline, the home list, at the geometry of docs/UI.md 2. When the firmware grows its own screen
 * module, this harness should call that instead of drawing a screen of its own.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lcd.h"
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

/* ---- the screens -------------------------------------------------------------------------------- */

/* The zones of docs/UI.md 2. */
#define BAR_X               2u                      /* title and message: 156 x 12, 26 characters */
#define BAR_W               156u
#define BAR_H               12u
#define MSG_Y               68u
#define ZONE_Y              12u                     /* everything between the two bars */
#define ZONE_H              56u
#define LABEL_Y             (ZONE_Y + LCD_ICON_BOX + 2u)   /* the icon, two blank rows, then the turned word */
#define LABEL_H             42u                     /* 7 characters of 6 pixels */
#define COL_TAP_L           2u                      /* tap outermost, hold inside it, mirrored on the right */
#define COL_HOLD_L          16u
#define COL_HOLD_R          132u
#define COL_TAP_R           146u
#define SEP_L               29u
#define SEP_R               129u
#define SEP_W               2u
#define FIELD_X             32u                     /* the field: 96 x 56 */
#define FIELD_W             96u
#define ROW_W               94u                     /* a list row: 94 x 12, 15 characters */
#define ROW_H               12u
#define ROWS_SEEN           4u
#define SCROLL_X            126u
#define SCROLL_W            2u
#define SCROLL_H            48u

/* One label column: its icon, then its word turned clockwise. A button that does nothing gets an empty column. */
static void label_column(unsigned x, bool hold, const char *word)
{
    lcd_icon(x, ZONE_Y, hold, word != NULL ? LCD_GREY : LCD_BLACK, LCD_BLACK);
    lcd_text_rot90(x, LABEL_Y, LCD_ICON_BOX, LABEL_H, &font_ter12b, word != NULL ? word : "",
                   LCD_WHITE, LCD_BLACK);
}

/* The rows of a list, the selected one inverted, and the scroll bar when there is more than a page. */
static void list_field(const char *const *rows, unsigned n, unsigned view, unsigned sel)
{
    for (unsigned r = 0; r < ROWS_SEEN; r++) {
        const char *text = view + r < n ? rows[view + r] : "";
        bool inverted = view + r == sel;

        lcd_text_at(FIELD_X, ZONE_Y + r * ROW_H, ROW_W, ROW_H, &font_ter12b, text,
                    inverted ? LCD_BLACK : LCD_WHITE, inverted ? LCD_WHITE : LCD_BLACK);
    }
    if (n > ROWS_SEEN) {
        unsigned thumb = (SCROLL_H * ROWS_SEEN + n / 2u) / n;

        lcd_fill(SCROLL_X, ZONE_Y, SCROLL_W, SCROLL_H, LCD_GREY);
        lcd_fill(SCROLL_X, ZONE_Y + (SCROLL_H - thumb) * view / (n - ROWS_SEEN), SCROLL_W, thumb, LCD_WHITE);
    } else {
        lcd_fill(SCROLL_X, ZONE_Y, SCROLL_W, SCROLL_H, LCD_BLACK);
    }
    /* The rows take 48 of the field's 56 rows of pixels; the rest of it is the field's own background. */
    lcd_fill(FIELD_X, ZONE_Y + ROWS_SEEN * ROW_H, FIELD_W, ZONE_H - ROWS_SEEN * ROW_H, LCD_BLACK);
}

/* docs/UI.md 5, "Список: дом": the home list with the second row selected. */
static void screen_list_home(void)
{
    static const char *const rows[] = { "Manual heating", "Stock reflow", "Lead-free 245C", "Dry 80C 20min" };

    lcd_text_at(BAR_X, 0, BAR_W, BAR_H, &font_ter12b, "Stock reflow for 1.6mm PCB", LCD_YELLOW, LCD_BLACK);
    label_column(COL_TAP_L, false, "up");
    label_column(COL_HOLD_L, true, "steps");
    label_column(COL_HOLD_R, true, "start");
    label_column(COL_TAP_R, false, "down");
    lcd_fill(SEP_L, ZONE_Y, SEP_W, ZONE_H, LCD_GREY);
    lcd_fill(SEP_R, ZONE_Y, SEP_W, ZONE_H, LCD_GREY);
    list_field(rows, 5, 0, 1);
    lcd_text_at(BAR_X, MSG_Y, BAR_W, BAR_H, &font_ter12b, "5 steps, up to 235C, 7 min", LCD_WHITE, LCD_BLACK);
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
    printf("%s: %u bytes on SPI1 in %u bands\n", path, bytes, bands);
    return 0;
}

/* The screen is black when the plate has drawn its zones, as lcd_init() leaves it before the first one. */
static void blank(void)
{
    memset(fb, 0, sizeof fb);
    bytes = bands = 0;
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";

    blank();
    screen_list_home();
    if (write_ppm(dir, "list_home") != 0) {
        return 1;
    }

    blank();
    sheet_big_font();
    return write_ppm(dir, "big_font");
}
