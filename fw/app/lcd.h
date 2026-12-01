#ifndef LCD_H
#define LCD_H

#include <stdbool.h>
#include <stdint.h>

#include "fonts.h"

#define LCD_WIDTH           160
#define LCD_HEIGHT          80

/*
 * RGB565, one name a meaning (docs/UI.md 2 and 4): grey the icons and the separators, white the values and the measured
 * curve, yellow the title, light blue the target and the plan, red hot and a fault, green reached and done.
 */
#define LCD_BLACK           0x0000u
#define LCD_WHITE           0xFFFFu
#define LCD_YELLOW          0xFFE0u
#define LCD_CYAN            0x07FFu
#define LCD_GREY            0x7BEFu
#define LCD_RED             0xF800u
#define LCD_GREEN           0x07E0u

/* The box of a button's icon, docs/UI.md 3, which is also the width of its column, docs/UI.md 2. */
#define LCD_ICON_BOX        12u

/* The rows of the Morse mark drawn under an icon: a dot for a tap, a dash for a hold (docs/UI.md 3). */
#define LCD_MARK_H          3u

/*
 * The backlight (LCD_BACKLIGHT_DEFAULT) and the whole ST7735 init as the Miniware bootloader does it, rotation 3 (160 x 80
 * landscape); the screen is cleared to black. spi1_init first: the display shares SPI1 with the W25Q64.
 */
void lcd_init(void);

/* Backlight level 1..9, 20 % to 100 % in steps of 10 %; the level is clamped to that range. */
#define LCD_BACKLIGHT_DEFAULT   7u      /* 80 %, as the stock's bootloader sets it */
void lcd_backlight(uint8_t level);

/* The panel revision in the factory block as the stock application reads it (100 = "1.00"), 0 if it does not decode. */
unsigned lcd_panel_rev(void);

/*
 * Drawing. Every call writes the rectangle it is given and not a pixel outside it, so the zones of the screen
 * (docs/UI.md 2) are drawn one by one and no frame buffer is needed; a rectangle reaching past the screen is
 * clipped. Each call goes out in bands of whole rows, with the display deselected and board_idle() run between the
 * bands, so a USB request that needs the W25Q64 waits for a band and never meets a display transfer half done.
 * None of this may run from an interrupt: the bands share one buffer.
 */

/* The rectangle filled with one colour. */
void lcd_fill(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t color);

/* Text in the rectangle, clipped to it: its first line starts at the top left, everything else in it becomes bg. */
void lcd_text_at(unsigned x, unsigned y, unsigned w, unsigned h, const struct font *font, const char *s,
                 uint16_t fg, uint16_t bg);

/*
 * A run of pixels, for the chart of docs/UI.md 4: both ends are drawn, the order of the two does not matter. Dotted
 * leaves every other pixel as it was (the pixels of (x + y) even are the ones drawn, so a dotted run put next to
 * another lines up with it), which costs a window a dot: the plan of a chart is dotted, the measured curve is not.
 */
void lcd_hline(unsigned x0, unsigned x1, unsigned y, uint16_t color, bool dotted);
void lcd_vline(unsigned x, unsigned y0, unsigned y1, uint16_t color, bool dotted);

/*
 * A picture w x h pixels, one bit a pixel: rows[r] holds row r, its bit 0 the leftmost pixel, and a bit set takes
 * fg, a bit clear bg. w is at most 16. The rectangle is written whole and is not clipped: it has to be on the
 * screen. The icons of the buttons are drawn with this (docs/UI.md 3).
 */
void lcd_bits(unsigned x, unsigned y, unsigned w, unsigned h, const uint16_t *rows, uint16_t fg, uint16_t bg);

/*
 * The same, for a picture wider than 16 pixels: every row takes (w + 7) / 8 bytes, bit 0 of the first byte is the
 * leftmost pixel and the bits past the width of the last byte are ignored. The rectangle is written whole and is
 * not clipped.
 */
void lcd_image(unsigned x, unsigned y, unsigned w, unsigned h, const uint8_t *bits, uint16_t fg, uint16_t bg);

/*
 * The Morse mark of a press, 12 x LCD_MARK_H at x, y, drawn under the icon it belongs to (docs/UI.md 3): a dot for
 * a tap, a dash lying across for a hold, both with rounded ends. The box is written whole, so bg takes away the
 * mark that was there.
 */
void lcd_icon(unsigned x, unsigned y, bool hold, uint16_t fg, uint16_t bg);

/* One line of text with its top at row y, across the whole width: lcd_text_at on a rectangle the size of a line. */
void lcd_text_line(unsigned y, const struct font *font, const char *s, uint16_t fg, uint16_t bg);

#endif
