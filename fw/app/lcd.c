/*
 * ST7735 display, 160 x 80, on SPI1 next to the W25Q64 (spi.c): CS PA4, D/C PD5, RES PD6, backlight TIM1_CH1 on
 * PA8. The stock application leaves all of it to the Miniware bootloader (docs/mhp50.md 1.5); this does it all as the
 * bootloader does (docs/mhp50.md 1.7). Drawing writes one rectangle of the screen at a time, in bands of whole rows
 * put together in band[]; each band is one ST7735 window and one transfer that ends with CS high, and board_idle()
 * runs between the bands (in the application it does the USB work on the W25Q64): a USB request that needs the
 * W25Q64 waits for a band and never meets a display transfer half done.
 */

#include <stdbool.h>

#include "lcd.h"
#include "board.h"
#include "spi.h"

#define PIN_BACKLIGHT       8               /* PA8, TIM1_CH1 */
#define PIN_DC              5               /* PD5: 0 command, 1 data */
#define PIN_RES             6               /* PD6: held high, the bootloader gives no reset pulse either */

/*
 * TIM1 on PCLK2 = 96 MHz, /96 to 1 MHz, 50 counts a period: 20 kHz, and a percent of brightness is half a count high.
 * The bootloader's tim1_backlight_init 0x0800359C (PWM mode 1, no compare preload, auto-reload preload, MOE) and
 * backlight_set_pct(80); level LCD_BACKLIGHT_DEFAULT is the same 80 %.
 */
#define BACKLIGHT_PSC       95u
#define BACKLIGHT_ARR       49u

#define ST_SWRESET          0x01u
#define ST_SLPOUT           0x11u
#define ST_CASET            0x2Au
#define ST_RASET            0x2Bu
#define ST_RAMWR            0x2Cu
#define RESET_WAIT_MS       120u

/*
 * The rest of lcd_init 0x08002054 of the bootloader after its two SWRESET and SLPOUT: command, number of parameters,
 * parameters. MADCTL A8 is its rotation 3; 0x21 turns inversion on, 0x29 the display.
 */
static const uint8_t init_sequence[] = {
    0xB1, 3, 0x01, 0x2C, 0x2D,                          /* frame rate: normal mode */
    0xB2, 3, 0x01, 0x2C, 0x2D,                          /* idle mode */
    0xB3, 6, 0x01, 0x2C, 0x2D, 0x01, 0x2C, 0x2D,        /* partial mode */
    0xB4, 1, 0x07,                                      /* inversion control */
    0xC0, 3, 0xA2, 0x02, 0x84,                          /* power control 1 to 5 */
    0xC1, 1, 0xC5,
    0xC2, 2, 0x0A, 0x00,
    0xC3, 2, 0x8A, 0x2A,
    0xC4, 2, 0x8A, 0xEE,
    0xC5, 1, 0x0E,                                      /* VCOM */
    0xE0, 16, 0x02, 0x1C, 0x07, 0x12, 0x37, 0x32, 0x29, 0x2D,   /* gamma, positive */
              0x29, 0x25, 0x2B, 0x39, 0x00, 0x01, 0x03, 0x10,
    0xE1, 16, 0x03, 0x1D, 0x07, 0x06, 0x2E, 0x2C, 0x29, 0x2D,   /* gamma, negative */
              0x2E, 0x2E, 0x37, 0x3F, 0x00, 0x00, 0x02, 0x10,
    0x3A, 1, 0x05,                                      /* 16 bits a pixel */
    0x36, 1, 0xA8,                                      /* MADCTL: rotation 3 */
    0x21, 0,
    0x29, 0,
};

/*
 * The factory block 0x08002A00 inside the bootloader, decoded as the bootloader's service op 0 (svc_op0_hwver
 * 0x08001A6E) does and re/boot/idblock.py repeats: every byte XOR 0xE3; the CRC-32 of the first 0x22 bytes must equal
 * the last four XOR 0x69; the field key is the first two bytes XOR 0x90, and the revision string is the five bytes
 * from 0x18 XOR the key's byte. The XOR bytes are the bootloader's keys put through xkey().
 */
#ifndef ID_BLOCK_ADDR                       /* a host build (tools/proto) points it at a buffer of its own */
#define ID_BLOCK_ADDR       0x08002A00u
#endif
#define ID_BLOCK_LEN        0x26u
#define ID_CRC_OFFSET       0x22u
#define ID_REV_OFFSET       0x18u
#define ID_REV_LEN          5u
#define ID_XOR_BLOCK        0xE3u
#define ID_XOR_CRC          0x69u
#define ID_XOR_FIELD        0x90u

/*
 * Window offsets for rotations 2-4, as the stock lcd_set_window 0x0801C4EC picks them by the panel revision: below
 * 102 x + 1, y + 26 (the bootloader's own, whatever the revision), from 102 x + 0, y + 24. Below 100, a block that
 * does not decode among them, the stock sets no window at all; here it gets the first pair.
 */
#define REV_NARROW_END      102u

static unsigned panel_rev;
static uint8_t x_offset, y_offset;

void lcd_backlight(uint8_t level)
{
    if (level < 1u) {
        level = 1u;
    } else if (level > 9u) {
        level = 9u;
    }
    TIM1->CH1CVR = (20u + (level - 1u) * 10u) / 2u;     /* 20 .. 100 % of BACKLIGHT_ARR + 1 counts */
}

static void backlight_init(void)
{
    RCC->APB2PCENR |= RCC_IOPAEN | RCC_TIM1EN;
    RCC->APB2PRSTR |= RCC_TIM1RST;
    RCC->APB2PRSTR &= ~RCC_TIM1RST;
    TIM1->PSC = BACKLIGHT_PSC;
    TIM1->ATRLR = BACKLIGHT_ARR;
    TIM1->CHCTLR1 = TIM_OC1M_2 | TIM_OC1M_1;            /* PWM mode 1: high while the counter is below CH1CVR */
    TIM1->CCER = TIM_CC1E;
    TIM1->BDTR = TIM_MOE;
    TIM1->SWEVGR = TIM_UG;
    TIM1->CTLR1 = TIM_ARPE | TIM_CEN;
    gpio_cfg(GPIOA, PIN_BACKLIGHT, GPIO_AF_PP);
    lcd_backlight(LCD_BACKLIGHT_DEFAULT);
}

/* One XOR byte from a 16-bit key, the bootloader's obf_xor 0x08000EAE. */
static uint8_t xkey(uint16_t k)
{
    uint8_t b = (uint8_t)(k >> 3);
    uint8_t c = (uint8_t)(k >> 5);

    return (uint8_t)((c & ~b) ^ (uint8_t)k ^ b);
}

/* The bootloader's CRC-32 (0x080008D4): reflected 0xEDB88320, initial value 0xFFFFFFFF, no final XOR. */
static uint32_t crc32_boot(const uint8_t *p, unsigned n)
{
    uint32_t crc = 0xFFFFFFFFu;

    while (n--) {
        crc ^= *p++;
        for (unsigned i = 0; i < 8; i++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return crc;
}

/*
 * bl_get_panel_rev 0x0801AE70: the revision string with its NUL inside the five bytes, as a number with two decimals
 * ("1.00" = 100), at most 999; 0 for a bad CRC or a longer string.
 */
static unsigned read_panel_rev(void)
{
    const volatile uint8_t *raw = (const volatile uint8_t *)ID_BLOCK_ADDR;
    uint8_t block[ID_BLOCK_LEN];
    uint32_t crc = 0;

    for (unsigned i = 0; i < ID_BLOCK_LEN; i++) {
        block[i] = raw[i] ^ ID_XOR_BLOCK;
    }
    for (unsigned i = 0; i < 4; i++) {
        crc |= (uint32_t)(block[ID_CRC_OFFSET + i] ^ ID_XOR_CRC) << (8u * i);
    }
    if (crc32_boot(block, ID_CRC_OFFSET) != crc) {
        return 0;
    }

    uint8_t x = xkey((uint16_t)((block[0] ^ ID_XOR_FIELD) | (block[1] ^ ID_XOR_FIELD) << 8));
    unsigned whole = 0, hundredths = 0, scale = 10;
    bool dot = false;

    for (unsigned i = 0; i < ID_REV_LEN; i++) {
        char c = (char)(block[ID_REV_OFFSET + i] ^ x);

        if (c == '\0') {
            unsigned rev = whole * 100u + hundredths;

            return rev < 1000u ? rev : 999u;
        }
        if (c == '.' && !dot) {
            dot = true;
        } else if (c >= '0' && c <= '9' && !dot) {
            whole = whole * 10u + (unsigned)(c - '0');
        } else if (c >= '0' && c <= '9') {
            hundredths += (unsigned)(c - '0') * scale;
            scale /= 10u;
        } else {
            break;
        }
    }
    return 0;
}

static void lcd_begin(uint8_t command)
{
    gpio_clear(GPIOA, SPI1_DISPLAY_CS);
    gpio_clear(GPIOD, PIN_DC);
    spi1_xfer(command);
    gpio_set(GPIOD, PIN_DC);
}

static void lcd_end(void)
{
    gpio_set(GPIOA, SPI1_DISPLAY_CS);
}

static void lcd_command(uint8_t command, const uint8_t *params, unsigned n)
{
    lcd_begin(command);
    while (n--) {
        spi1_xfer(*params++);
    }
    lcd_end();
}

/* Columns x0..x1, rows y0..y1, then RAMWR with CS left low: the pixels follow, lcd_end() closes. */
static void lcd_window(unsigned x0, unsigned y0, unsigned x1, unsigned y1)
{
    x0 += x_offset;
    x1 += x_offset;
    y0 += y_offset;
    y1 += y_offset;

    uint8_t cols[4] = { (uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1 };
    uint8_t rows[4] = { (uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1 };

    lcd_command(ST_CASET, cols, sizeof cols);
    lcd_command(ST_RASET, rows, sizeof rows);
    lcd_begin(ST_RAMWR);
}

static void lcd_pixel(uint16_t color)
{
    spi1_xfer((uint8_t)(color >> 8));
    spi1_xfer((uint8_t)color);
}

void lcd_init(void)
{
    backlight_init();

    panel_rev = read_panel_rev();
    x_offset = panel_rev < REV_NARROW_END ? 1u : 0u;
    y_offset = panel_rev < REV_NARROW_END ? 26u : 24u;

    RCC->APB2PCENR |= RCC_IOPDEN;
    gpio_set(GPIOD, PIN_DC);
    gpio_cfg(GPIOD, PIN_DC, GPIO_OUT_PP);
    gpio_set(GPIOD, PIN_RES);
    gpio_cfg(GPIOD, PIN_RES, GPIO_OUT_PP);

    lcd_command(ST_SWRESET, 0, 0);
    delay_ms(RESET_WAIT_MS);
    lcd_command(ST_SWRESET, 0, 0);
    delay_ms(RESET_WAIT_MS);
    lcd_command(ST_SLPOUT, 0, 0);
    delay_ms(RESET_WAIT_MS);
    for (unsigned i = 0; i < sizeof init_sequence; i += 2u + init_sequence[i + 1u]) {
        lcd_command(init_sequence[i], &init_sequence[i + 2u], init_sequence[i + 1u]);
    }

    lcd_window(0, 0, LCD_WIDTH - 1u, LCD_HEIGHT - 1u);
    for (unsigned i = 0; i < LCD_WIDTH * LCD_HEIGHT; i++) {
        lcd_pixel(LCD_BLACK);
    }
    lcd_end();
}

unsigned lcd_panel_rev(void)
{
    return panel_rev;
}

/*
 * The glyph of a character, or 0. A font's glyphs are in the order of its character set (tools/mkfont.py), so for
 * the text font, whose set is a run of ASCII, the character's distance from the first glyph is the answer at once;
 * the search behind it is for the big font, whose set is not a run. Text costs a lookup a character a row of
 * pixels, which is why the first line is worth having.
 */
static const struct font_glyph *glyph(const struct font *font, char c)
{
    unsigned i = (unsigned)(c - font->glyphs[0].ch);

    if (i < font->count && font->glyphs[i].ch == c) {
        return &font->glyphs[i];
    }
    for (i = 0; i < font->count; i++) {
        if (font->glyphs[i].ch == c) {
            return &font->glyphs[i];
        }
    }
    return 0;
}

/*
 * One band of a rectangle being drawn: as many whole rows of it as fit, 1 KB of them, which is about half a
 * millisecond of SPI1 at 24 MHz. Wider bands would save window commands (11 bytes each) and make the display hold
 * SPI1 longer; this is not reentrant, and nothing draws from an interrupt.
 */
#define BAND_PIXELS         512u

static uint16_t band[BAND_PIXELS];

/* Rows of a rectangle w wide that fit in band[]; w is never wider than the screen, so at least one row does. */
static unsigned band_rows(unsigned w)
{
    unsigned rows = BAND_PIXELS / w;

    return rows != 0 ? rows : 1u;
}

/* The first n * w pixels of band[] into the n rows from y of the rectangle at x, w wide; then a USB poll. */
static void band_out(unsigned x, unsigned y, unsigned w, unsigned n)
{
    unsigned count = n * w;

    lcd_window(x, y, x + w - 1u, y + n - 1u);
    for (unsigned i = 0; i < count; i++) {
        lcd_pixel(band[i]);
    }
    lcd_end();
    board_idle();
}

/* The rectangle cut down to what is on the screen; false when nothing of it is. */
static bool clip(unsigned *x, unsigned *y, unsigned *w, unsigned *h)
{
    if (*x >= LCD_WIDTH || *y >= LCD_HEIGHT) {
        return false;
    }
    if (*w > LCD_WIDTH - *x) {
        *w = LCD_WIDTH - *x;
    }
    if (*h > LCD_HEIGHT - *y) {
        *h = LCD_HEIGHT - *y;
    }
    return *w != 0 && *h != 0;
}

void lcd_fill(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t color)
{
    unsigned per, count;

    if (!clip(&x, &y, &w, &h)) {
        return;
    }
    per = band_rows(w);
    count = per * w;
    for (unsigned i = 0; i < count; i++) {
        band[i] = color;
    }
    for (unsigned r = 0; r < h; r += per) {
        band_out(x, y + r, w, h - r < per ? h - r : per);
    }
}

/*
 * Row r of a box w wide holding the text: bg wherever no glyph reaches, so a box taller than the font's line is
 * cleared below the text, and a glyph crossing the right edge is cut there.
 */
static void text_row(uint16_t *row, unsigned w, const struct font *font, const char *s, unsigned r,
                     uint16_t fg, uint16_t bg)
{
    int x = 0;

    for (unsigned i = 0; i < w; i++) {
        row[i] = bg;
    }
    for (const char *p = s; *p != '\0'; p++) {
        const struct font_glyph *g = glyph(font, *p);

        if (g == 0) {
            continue;
        }
        int j = (int)r - (font->ascent - g->yoff - g->h);   /* the glyph's own row */

        if (j >= 0 && j < g->h) {
            const uint8_t *bits = font->bitmap + g->offset;
            unsigned n = (unsigned)j * g->w;

            for (int i = 0; i < g->w; i++, n++) {
                int px = x + g->xoff + i;

                if ((bits[n >> 3] & (1u << (n & 7u))) && px >= 0 && px < (int)w) {
                    row[px] = fg;
                }
            }
        }
        x += g->adv;
    }
}

void lcd_text_at(unsigned x, unsigned y, unsigned w, unsigned h, const struct font *font, const char *s,
                 uint16_t fg, uint16_t bg)
{
    unsigned per;

    if (!clip(&x, &y, &w, &h)) {
        return;
    }
    per = band_rows(w);
    for (unsigned r = 0; r < h; r += per) {
        unsigned n = h - r < per ? h - r : per;

        for (unsigned i = 0; i < n; i++) {
            text_row(band + i * w, w, font, s, r + i, fg, bg);
        }
        band_out(x, y + r, w, n);
    }
}

void lcd_hline(unsigned x0, unsigned x1, unsigned y, uint16_t color, bool dotted)
{
    if (x1 < x0) {
        unsigned t = x0;

        x0 = x1;
        x1 = t;
    }
    if (!dotted) {
        lcd_fill(x0, y, x1 - x0 + 1u, 1u, color);
        return;
    }
    for (unsigned x = x0; x <= x1; x++) {
        if (((x + y) & 1u) == 0u) {
            lcd_fill(x, y, 1u, 1u, color);
        }
    }
}

void lcd_vline(unsigned x, unsigned y0, unsigned y1, uint16_t color, bool dotted)
{
    if (y1 < y0) {
        unsigned t = y0;

        y0 = y1;
        y1 = t;
    }
    if (!dotted) {
        lcd_fill(x, y0, 1u, y1 - y0 + 1u, color);
        return;
    }
    for (unsigned y = y0; y <= y1; y++) {
        if (((x + y) & 1u) == 0u) {
            lcd_fill(x, y, 1u, 1u, color);
        }
    }
}

void lcd_bits(unsigned x, unsigned y, unsigned w, unsigned h, const uint16_t *rows, uint16_t fg, uint16_t bg)
{
    unsigned per;

    if (w > 16u || x + w > LCD_WIDTH || y + h > LCD_HEIGHT) {
        return;
    }
    per = band_rows(w);
    for (unsigned r0 = 0; r0 < h; r0 += per) {
        unsigned n = h - r0 < per ? h - r0 : per;

        for (unsigned r = 0; r < n; r++) {
            for (unsigned i = 0; i < w; i++) {
                band[r * w + i] = (rows[r0 + r] & (uint16_t)(1u << i)) != 0 ? fg : bg;
            }
        }
        band_out(x, y + r0, w, n);
    }
}

void lcd_image(unsigned x, unsigned y, unsigned w, unsigned h, const uint8_t *bits, uint16_t fg, uint16_t bg)
{
    unsigned stride = (w + 7u) / 8u;
    unsigned per;

    if (w == 0u || x + w > LCD_WIDTH || y + h > LCD_HEIGHT) {
        return;
    }
    per = band_rows(w);
    for (unsigned r0 = 0; r0 < h; r0 += per) {
        unsigned n = h - r0 < per ? h - r0 : per;

        for (unsigned r = 0; r < n; r++) {
            const uint8_t *row = &bits[(r0 + r) * stride];

            for (unsigned i = 0; i < w; i++) {
                band[r * w + i] = (row[i / 8u] & (uint8_t)(1u << (i % 8u))) != 0 ? fg : bg;
            }
        }
        band_out(x, y + r0, w, n);
    }
}

/*
 * The dot of a tap and the dash of a hold, Morse lying across under the icon.
 *        ##     
 *       ####    
 *        ##     
 *
 *     ########  
 *    ########## 
 *     ########  
 */
static const uint16_t mark_tap[LCD_MARK_H] = {
    0x060, 0x0F0, 0x060
};
static const uint16_t mark_hold[LCD_MARK_H] = {
    0x3FC, 0x7FE, 0x3FC
};

void lcd_icon(unsigned x, unsigned y, bool hold, uint16_t fg, uint16_t bg)
{
    lcd_bits(x, y, LCD_ICON_BOX, LCD_MARK_H, hold ? mark_hold : mark_tap, fg, bg);
}

void lcd_text_line(unsigned y, const struct font *font, const char *s, uint16_t fg, uint16_t bg)
{
    lcd_text_at(0, y, LCD_WIDTH, (unsigned)(font->ascent + font->descent), font, s, fg, bg);
}
