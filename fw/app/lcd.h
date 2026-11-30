#ifndef LCD_H
#define LCD_H

#include <stdbool.h>
#include <stdint.h>

#include "fonts.h"

#define LCD_WIDTH           160
#define LCD_HEIGHT          80

/*
 * RGB565, one name a meaning (docs/UI.md 7): grey the icons and the separators, white the values and the measured
 * curve, yellow the title, light blue the target and the plan, red hot and a fault, green reached and done.
 */
#define LCD_BLACK           0x0000u
#define LCD_WHITE           0xFFFFu
#define LCD_YELLOW          0xFFE0u
#define LCD_CYAN            0x07FFu
#define LCD_GREY            0x7BEFu
#define LCD_RED             0xF800u
#define LCD_GREEN           0x07E0u

/* The box of a press icon, docs/UI.md 3, and the width of a button's label column, docs/UI.md 2. */
#define LCD_ICON_BOX        12u

/*
 * The backlight (80 %) and the whole ST7735 init as the Miniware bootloader does it, rotation 3 (160 x 80
 * landscape); the screen is cleared to black. spi1_init first: the display shares SPI1 with the W25Q64.
 */
void lcd_init(void);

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
 * The same text with every glyph turned 90 degrees clockwise, so it reads top to bottom with the tops of the letters
 * to the right (docs/UI.md 3): a glyph takes the font's line height across the rectangle and its advance down it,
 * and the rectangle is cleared to bg as above.
 */
void lcd_text_rot90(unsigned x, unsigned y, unsigned w, unsigned h, const struct font *font, const char *s,
                    uint16_t fg, uint16_t bg);

/*
 * A run of pixels, for the chart of docs/UI.md 4: both ends are drawn, the order of the two does not matter. Dotted
 * leaves every other pixel as it was (the pixels of (x + y) even are the ones drawn, so a dotted run put next to
 * another lines up with it), which costs a window a dot: the plan of a chart is dotted, the measured curve is not.
 */
void lcd_hline(unsigned x0, unsigned x1, unsigned y, uint16_t color, bool dotted);
void lcd_vline(unsigned x, unsigned y0, unsigned y1, uint16_t color, bool dotted);

/*
 * One press icon of docs/UI.md 3 in the whole 12 x 12 box at x, y: a bar 8 x 4 across the middle of the box for a
 * tap, a block 8 x 12 the height of the box for a hold. The box is written whole, so bg takes away the icon that
 * was there.
 */
void lcd_icon(unsigned x, unsigned y, bool hold, uint16_t fg, uint16_t bg);

/* One line of text with its top at row y, across the whole width: lcd_text_at on a rectangle the size of a line. */
void lcd_text_line(unsigned y, const struct font *font, const char *s, uint16_t fg, uint16_t bg);

#endif
