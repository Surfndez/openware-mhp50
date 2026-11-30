#ifndef LCD_H
#define LCD_H

#include <stdint.h>

#include "fonts.h"

#define LCD_WIDTH           160
#define LCD_HEIGHT          80

/* RGB565 */
#define LCD_BLACK           0x0000u
#define LCD_WHITE           0xFFFFu
#define LCD_YELLOW          0xFFE0u
#define LCD_CYAN            0x07FFu

/*
 * The backlight (80 %) and the whole ST7735 init as the Miniware bootloader does it, rotation 3 (160 x 80
 * landscape); the screen is cleared to black. spi1_init first: the display shares SPI1 with the W25Q64.
 */
void lcd_init(void);

/* The panel revision in the factory block as the stock application reads it (100 = "1.00"), 0 if it does not decode. */
unsigned lcd_panel_rev(void);

/*
 * One line of text with its top at row y, across the whole width: the line's rows are cleared to bg around the text.
 * Calls board_idle() between its rows, with the display deselected.
 */
void lcd_text_line(unsigned y, const struct font *font, const char *s, uint16_t fg, uint16_t bg);

#endif
