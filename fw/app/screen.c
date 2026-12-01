/*
 * The screens of docs/UI.md 5. One call draws one screen out of the structure of screen.h, through the primitives of
 * lcd.c: the zones of docs/UI.md 2 tile the glass, so every pixel of the screen is written and nothing of the screen
 * before is left behind. The only pixels no zone claims are four columns of the gaps around the separators,
 * x = 12, 15, 144 and 147, which nothing ever draws into and lcd_init() leaves black.
 *
 * The buttons speak in icons (docs/UI.md 3), so the only text this file builds itself is the setpoint line; the
 * title and the message come in ready, because what they say is the application's decision.
 */

#include "screen.h"

#include "fonts.h"
#include "lcd.h"

/* The zones of docs/UI.md 2. */
#define BAR_X               2u                              /* title and message: 156 x 12, 26 characters */
#define BAR_W               156u
#define BAR_H               12u
#define TITLE_Y             0u
#define MSG_Y               68u
#define ZONE_Y              12u                             /* everything between the two bars */
#define ZONE_H              56u
#define COL_L               0u                              /* one column a side: the tap above, the hold under it */
#define COL_R               148u
#define TAP_Y               (ZONE_Y + 8u)                   /* icon 12, its mark 3, a blank row between them */
#define HOLD_Y              (TAP_Y + LCD_ICON_BOX + LCD_MARK_H + 9u)
#define SEP_L               13u
#define SEP_R               145u
#define SEP_W               2u
#define FIELD_X             16u                             /* the field: 128 x 56 */
#define FIELD_W             128u
#define ROW_W               126u                            /* a row of a list: 126 x 12, 21 characters */
#define ROW_H               12u
#define SCROLL_X            142u
#define SCROLL_W            2u
#define SCROLL_H            48u
#define TEXT_W              6u                              /* one character of the text font */
#define TEXT_H              12u

/*
 * The big temperature: its box starts at the top of the field, and Terminus Bold 32 is drawn as its author drew it,
 * 13 x 20 of ink in a cell 16 x 32 (docs/SPEC.md 1), which puts the ink in the middle of the 32 rows docs/UI.md 2
 * gives the number. The C goes right after it, at the top of the number as docs/UI.md 2 places it.
 */
#define BIG_Y               ZONE_Y
#define BIG_ADV             16u
#define UNIT_Y              16u

/*
 * The two lines of watts beside the number, in the text font against the right edge of the field: what the plate
 * takes now in white, what the input allows under it in grey, each behind a small picture saying which it is. "100W"
 * is 4 characters; the column is the picture, a gap and them; the number is centred in what is left of the field to
 * the left of the column.
 */
#define POWER_TEXT_W        (4u * TEXT_W)
#define POWER_ICON_W        8u
#define POWER_ICON_H        11u
#define POWER_ICON_GAP      2u
#define POWER_W             (POWER_ICON_W + POWER_ICON_GAP + POWER_TEXT_W)
#define POWER_X             (FIELD_X + FIELD_W - POWER_W)
#define POWER_TEXT_X        (POWER_X + POWER_ICON_W + POWER_ICON_GAP)
#define POWER_Y             16u                             /* the line of the C of the number */
#define POWER_GAP           2u                              /* between the two lines */

/* The setpoint line of manual heating, and the chart under the number (docs/UI.md 4): curves, then the time axis. */
#define LINE2_Y             48u
#define CHART_Y             46u
#define CHART_H             21u                             /* y 46-66; the axis is the row below them */
#define CHART_AXIS_Y        67u

/* The length of a string, and its characters, without the C library. */
static unsigned str_len(const char *s)
{
    unsigned n = 0;

    while (s != 0 && s[n] != '\0') {
        n++;
    }
    return n;
}

/* v in decimal at p; the end of what was written. */
static char *put_int(char *p, int v)
{
    char digits[6];
    unsigned n = 0;
    unsigned u = v < 0 ? (unsigned)-v : (unsigned)v;

    if (v < 0) {
        *p++ = '-';
    }
    do {
        digits[n++] = (char)('0' + u % 10u);
        u /= 10u;
    } while (u != 0 && n < sizeof digits);
    while (n-- != 0) {
        *p++ = digits[n];
    }
    return p;
}

/* 0.1 C to whole degrees, to the nearest: the screen carries no tenths (docs/UI.md 2). */
static int whole_c(int16_t dc)
{
    return dc >= 0 ? (dc + 5) / 10 : -((-dc + 5) / 10);
}

/* One bar of 26 characters: the left text, cut where the right text begins, and the right text against the edge. */
static void bar(unsigned y, const char *left, const char *right, uint16_t color)
{
    char line[SCREEN_BAR_CHARS + 1u];
    unsigned rl = str_len(right);
    unsigned room;

    left = left != 0 ? left : "";
    if (rl > SCREEN_BAR_CHARS) {
        rl = SCREEN_BAR_CHARS;
    }
    room = SCREEN_BAR_CHARS - rl;
    if (rl != 0u && room != 0u) {
        room--;                                             /* a blank between the two parts */
    }
    for (unsigned i = 0; i < SCREEN_BAR_CHARS; i++) {
        line[i] = ' ';
    }
    line[SCREEN_BAR_CHARS] = '\0';
    for (unsigned i = 0; i < room && left[i] != '\0'; i++) {
        line[i] = left[i];
    }
    for (unsigned i = 0; i < rl; i++) {
        line[SCREEN_BAR_CHARS - rl + i] = right[i];
    }
    lcd_text_at(BAR_X, y, BAR_W, BAR_H, &font_ter12b, line, color, LCD_BLACK);
}

/*
 * The icons a button can carry (docs/UI.md 3). Each is 12 x 12, a bit a pixel, drawn by lcd_bits(): the pictures
 * below are the icons themselves, so what the glass shows is read off this file.
 */
enum icon {
    ICON_NONE, ICON_UP, ICON_DOWN, ICON_COLDER, ICON_HOTTER, ICON_START, ICON_STOP, ICON_BACK, ICON_SET, ICON_STEPS,
    ICON_GEAR, ICON_DONE, ICON_EDIT,
};

static const uint16_t icon_bits[][LCD_ICON_BOX] = {
    /*
     *               
     *        ##     
     *       ####    
     *      ######   
     *     ########  
     *    ########## 
     *       ####    
     *       ####    
     *       ####    
     *       ####    
     *               
     *               
     */
    { 0x000, 0x060, 0x0F0, 0x1F8, 0x3FC, 0x7FE, 0x0F0, 0x0F0, 0x0F0, 0x0F0, 0x000, 0x000 },
    /*
     *               
     *       ####    
     *       ####    
     *       ####    
     *       ####    
     *    ########## 
     *     ########  
     *      ######   
     *       ####    
     *        ##     
     *               
     *               
     */
    { 0x000, 0x0F0, 0x0F0, 0x0F0, 0x0F0, 0x7FE, 0x3FC, 0x1F8, 0x0F0, 0x060, 0x000, 0x000 },
    /*
     *               
     *               
     *               
     *               
     *               
     *     ########  
     *     ########  
     *               
     *               
     *               
     *               
     *               
     */
    { 0x000, 0x000, 0x000, 0x000, 0x000, 0x3FC, 0x3FC, 0x000, 0x000, 0x000, 0x000, 0x000 },
    /*
     *               
     *               
     *        ##     
     *        ##     
     *        ##     
     *     ########  
     *     ########  
     *        ##     
     *        ##     
     *        ##     
     *               
     *               
     */
    { 0x000, 0x000, 0x060, 0x060, 0x060, 0x3FC, 0x3FC, 0x060, 0x060, 0x060, 0x000, 0x000 },
    /*
     *               
     *       #       
     *       ##      
     *       ###     
     *       ####    
     *       #####   
     *       #####   
     *       ####    
     *       ###     
     *       ##      
     *       #       
     *               
     */
    { 0x000, 0x010, 0x030, 0x070, 0x0F0, 0x1F0, 0x1F0, 0x0F0, 0x070, 0x030, 0x010, 0x000 },
    /*
     *               
     *               
     *     ########  
     *     ########  
     *     ########  
     *     ########  
     *     ########  
     *     ########  
     *     ########  
     *     ########  
     *               
     *               
     */
    { 0x000, 0x000, 0x3FC, 0x3FC, 0x3FC, 0x3FC, 0x3FC, 0x3FC, 0x3FC, 0x3FC, 0x000, 0x000 },
    /*
     *               
     *               
     *        ##     
     *       ###     
     *      ####     
     *     ##########
     *     ##########
     *      ####     
     *       ###     
     *        ##     
     *               
     *               
     */
    { 0x000, 0x000, 0x060, 0x070, 0x078, 0xFFC, 0xFFC, 0x078, 0x070, 0x060, 0x000, 0x000 },
    /*
     *               
     *       ##   #  
     *       ##      
     *       ##   #  
     *       ##      
     *       ##   #  
     *       ##      
     *      ####     
     *     ######    
     *     ######    
     *      ####     
     *               
     */
    { 0x000, 0x230, 0x030, 0x230, 0x030, 0x230, 0x030, 0x078, 0x0FC, 0x0FC, 0x078, 0x000 },
    /*
     *               
     *               
     *     ## ###### 
     *               
     *               
     *     ## ###### 
     *               
     *               
     *     ## ###### 
     *               
     *               
     *               
     */
    { 0x000, 0x000, 0x7EC, 0x000, 0x000, 0x7EC, 0x000, 0x000, 0x7EC, 0x000, 0x000, 0x000 },
    /*
     *       ####    
     *    ## #### ## 
     *    ########## 
     *     ###  ###  
     *   ####    ####
     *   ####    ####
     *   ####    ####
     *   ####    ####
     *     ###  ###  
     *    ########## 
     *    ## #### ## 
     *       ####    
     */
    { 0x0F0, 0x6F6, 0x7FE, 0x39C, 0xF0F, 0xF0F, 0xF0F, 0xF0F, 0x39C, 0x7FE, 0x6F6, 0x0F0 },
    /*
     *               
     *             ##
     *            ###
     *           ### 
     *   ##     ###  
     *   ###   ###   
     *    ### ###    
     *     #####     
     *      ###      
     *       #       
     *               
     *               
     */
    { 0x000, 0xC00, 0xE00, 0x700, 0x383, 0x1C7, 0x0EE, 0x07C, 0x038, 0x010, 0x000, 0x000 },
    /*
     *               
     *           ##  
     *          #### 
     *         ##### 
     *        ####   
     *       ####    
     *      ####     
     *     ####      
     *    ####       
     *    ###        
     *    ##         
     *               
     */
    { 0x000, 0x300, 0x780, 0x7C0, 0x1E0, 0x0F0, 0x078, 0x03C, 0x01E, 0x00E, 0x006, 0x000 },
};

_Static_assert(sizeof icon_bits / sizeof icon_bits[0] == ICON_EDIT, "an icon without a picture");

/*
 * The USB trident of the disk mode: the round foot at the left, the arrow at the right, the square prong
 * above and the round one below. Drawn like the icons above, a bit a pixel, but it is wider than 16 pixels,
 * so it goes out through lcd_image().
 *
 *                                                     ###########
 *                                                     ###########
 *                                                     ###########
 *                                      ##########################
 *                                     ###########################
 *                                    ############################
 *                                   #############################
 *                                  ##############################                   #
 *                                 #######             ###########                   ##
 *      ###                       #######              ###########                   ####
 *    #######                    #######               ###########                   #####
 *   #########                  #######                                              #######
 *  ###########                #######                                               #########
 *  ###########################################################################################
 * ##############################################################################################
 * ################################################################################################
 * ##############################################################################################
 *  ###########################################################################################
 *  ###########                                  #######                             #########
 *   #########                                    #######                            #######
 *    #######                                      #######             ###           #####
 *      ###                                         #######          #######         ####
 *                                                   #######        #########        ##
 *                                                    #######################        #
 *                                                     #######################
 *                                                      ######################
 *                                                       #####################
 *                                                        ###################
 *                                                                  #########
 *                                                                   #######
 *                                                                     ###
 */
#define USB_W               96u
#define USB_H               31u
static const uint8_t usb_bits[USB_H * (USB_W / 8u)] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x7F, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x7F, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x7F, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xE0, 0xFF, 0xFF, 0x7F, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xF0, 0xFF, 0xFF, 0x7F, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xF8, 0xFF, 0xFF, 0x7F, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xFC, 0xFF, 0xFF, 0x7F, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xFE, 0xFF, 0xFF, 0x7F, 0x00, 0x00, 0x04, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x7F, 0x00, 0xF0, 0x7F, 0x00, 0x00, 0x0C, 0x00,
    0xE0, 0x00, 0x00, 0x80, 0x3F, 0x00, 0xF0, 0x7F, 0x00, 0x00, 0x3C, 0x00,
    0xF8, 0x03, 0x00, 0xC0, 0x1F, 0x00, 0xF0, 0x7F, 0x00, 0x00, 0x7C, 0x00,
    0xFC, 0x07, 0x00, 0xE0, 0x0F, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFC, 0x01,
    0xFE, 0x0F, 0x00, 0xF0, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFC, 0x07,
    0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x0F,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x3F,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x3F,
    0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x0F,
    0xFE, 0x0F, 0x00, 0x00, 0x00, 0xC0, 0x1F, 0x00, 0x00, 0x00, 0xFC, 0x07,
    0xFC, 0x07, 0x00, 0x00, 0x00, 0x80, 0x3F, 0x00, 0x00, 0x00, 0xFC, 0x01,
    0xF8, 0x03, 0x00, 0x00, 0x00, 0x00, 0x7F, 0x00, 0x70, 0x00, 0x7C, 0x00,
    0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFE, 0x00, 0xFC, 0x01, 0x3C, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFC, 0x01, 0xFE, 0x03, 0x0C, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF8, 0xFF, 0xFF, 0x03, 0x04, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0xFF, 0xFF, 0x07, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xE0, 0xFF, 0xFF, 0x07, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0, 0xFF, 0xFF, 0x07, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0xFF, 0xFF, 0x03, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFE, 0x03, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFC, 0x01, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x70, 0x00, 0x00, 0x00,
};

/*
 * docs/UI.md 6: what the four presses do on this screen, ICON_NONE where a press does nothing. The order is the
 * order of the columns across the screen: left tap, left hold, right hold, right tap.
 */
static void labels(const struct screen *s, uint8_t out[4])
{
    uint8_t start = s->can_start ? ICON_START : ICON_NONE;

    out[0] = out[1] = out[2] = out[3] = ICON_NONE;
    switch (s->id) {
    case SCREEN_LIST:
        out[0] = ICON_UP;                                   /* manual heating and settings: never fewer than two rows */
        out[3] = ICON_DOWN;
        if (s->sel == (int)s->n_rows - 1) {                 /* the last row is the settings: the right hold opens them,
                                                               as the right hold of a settings row opens its value */
            out[2] = ICON_GEAR;
        } else {
            if (s->sel == 0) {                              /* row 0 is manual heating: the right hold opens the choice
                                                               of how much, nothing starts from here */
                out[2] = ICON_SET;
            } else {
                if (!s->rows[s->sel].bad) {
                    out[1] = ICON_STEPS;
                }
                out[2] = start;
            }
        }
        break;
    case SCREEN_PICK:
        out[0] = ICON_UP;
        out[1] = ICON_BACK;
        out[3] = ICON_DOWN;
        if (s->sel == (int)s->n_rows - 1) {                 /* the last row opens the presets for editing */
            out[2] = ICON_EDIT;
        } else if (s->sel == (int)s->n_rows - 2) {          /* the one before it opens the setpoint of manual heating */
            out[2] = ICON_SET;
        } else {
            out[2] = start;                                 /* a preset: the right hold heats to it */
        }
        break;
    case SCREEN_SETTINGS:
    case SCREEN_PRESETS:
        if (s->editing) {                                   /* the taps change it, the right hold keeps it and the
                                                               left hold puts back what the row held */
            out[0] = ICON_COLDER;
            out[1] = ICON_BACK;
            out[2] = ICON_DONE;
            out[3] = ICON_HOTTER;
        } else {
            out[0] = ICON_UP;
            out[1] = ICON_BACK;
            out[2] = s->action ? ICON_START : ICON_EDIT;
            out[3] = ICON_DOWN;
        }
        break;
    case SCREEN_DISK:
        out[1] = ICON_BACK;
        break;
    case SCREEN_MANUAL:
        out[0] = ICON_COLDER;
        out[3] = ICON_HOTTER;
        out[1] = s->running ? ICON_NONE : ICON_BACK;        /* no leaving a run for the list */
        out[2] = s->running ? ICON_STOP : start;
        break;
    case SCREEN_STEPS:
        out[0] = ICON_UP;
        out[3] = ICON_DOWN;
        out[1] = ICON_BACK;
        out[2] = s->running ? ICON_STOP : start;
        break;
    case SCREEN_RUN:
        out[1] = ICON_STEPS;
        out[2] = ICON_STOP;
        break;
    case SCREEN_END:
        out[0] = ICON_BACK;                                 /* the left hold goes back, and so does any tap */
        out[1] = ICON_BACK;
        out[3] = ICON_BACK;
        break;
    }
}

/*
 * One button column of docs/UI.md 2: the icon of what a tap does at the top and the icon of the hold under it, each
 * with its Morse mark below it. A press that does nothing here leaves its place black.
 */
static void button_column(unsigned x, uint8_t tap, uint8_t hold)
{
    lcd_fill(x, ZONE_Y, LCD_ICON_BOX, ZONE_H, LCD_BLACK);
    if (tap != ICON_NONE) {
        lcd_bits(x, TAP_Y, LCD_ICON_BOX, LCD_ICON_BOX, icon_bits[tap - 1u], LCD_WHITE, LCD_BLACK);
        lcd_icon(x, TAP_Y + LCD_ICON_BOX + 1u, false, LCD_GREY, LCD_BLACK);
    }
    if (hold != ICON_NONE) {
        lcd_bits(x, HOLD_Y, LCD_ICON_BOX, LCD_ICON_BOX, icon_bits[hold - 1u], LCD_WHITE, LCD_BLACK);
        lcd_icon(x, HOLD_Y + LCD_ICON_BOX + 1u, true, LCD_GREY, LCD_BLACK);
    }
}

/*
 * The pictures before the watts, 8 x 11, one byte a row and bit 0 the leftmost pixel (lcd_image()): the heat of the
 * plate (waves over a hot surface), and where the power comes from, the USB trident of the USB-C input and the plug
 * of the DC socket.
 *
 *   heat        usb         plug
 *   #..#..#.    ...#....    ..#..#..
 *   .#..#..#    ..###...    ..#..#..
 *   .#..#..#    ...#..##    ########
 *   #..#..#.    ...#..##    ########
 *   #..#..#.    ...#.##.    ########
 *   .#..#..#    ...###..    .######.
 *   .#..#..#    ##.#....    ..####..
 *   #..#..#.    ####....    ...##...
 *   ........    ...#....    ...##...
 *   ########    ..###...    ...##...
 *   ########    ..###...    ...##...
 */
static const uint8_t power_heat_bits[POWER_ICON_H] = {
    0x49, 0x92, 0x92, 0x49, 0x49, 0x92, 0x92, 0x49, 0x00, 0xFF, 0xFF,
};
static const uint8_t power_usb_bits[POWER_ICON_H] = {
    0x08, 0x1C, 0xC8, 0xC8, 0x68, 0x38, 0x0B, 0x0F, 0x08, 0x1C, 0x1C,
};
static const uint8_t power_plug_bits[POWER_ICON_H] = {
    0x24, 0x24, 0xFF, 0xFF, 0xFF, 0x7E, 0x3C, 0x18, 0x18, 0x18, 0x18,
};

/* w watts as "45W" in 4 characters, blanks in front so that the W stands at the right edge; "999W" at most. */
static void put_watts(char out[6], unsigned w)
{
    char num[4];
    unsigned n = (unsigned)(put_int(num, (int)(w > 999u ? 999u : w)) - num);
    unsigned pad = 3u - n;

    for (unsigned i = 0; i < pad; i++) {
        out[i] = ' ';
    }
    for (unsigned i = 0; i < n; i++) {
        out[pad + i] = num[i];
    }
    out[3] = 'W';
    out[4] = '\0';
}

/*
 * The big temperature, centred in the field, and the C after it; h rows of the field from its top are written, which
 * is everything above whatever comes below the number. Dashes when there is nothing to measure (docs/UI.md 5). With
 * the watts shown the number is centred in the field less their column, and the column is written as well.
 */
static void field_big(const struct screen *s, unsigned h)
{
    char text[6];
    unsigned digits, w, x, room = s->power_shown ? FIELD_W - POWER_W : FIELD_W;
    uint16_t color = LCD_WHITE;

    if (s->plate_known) {
        digits = (unsigned)(put_int(text, whole_c(s->plate_dc)) - text);
        if (s->plate_dc > SCREEN_HOT_DC) {
            color = LCD_RED;
        }
    } else {
        text[0] = text[1] = '-';
        digits = 2u;
    }
    text[digits] = '\0';
    w = digits * BIG_ADV + (s->plate_known ? TEXT_W : 0u);  /* the C sits in the width of the number */
    if (w > room) {
        w = room;
    }
    x = FIELD_X + (room - w) / 2u;
    lcd_fill(FIELD_X, BIG_Y, x - FIELD_X, h, LCD_BLACK);
    lcd_text_at(x, BIG_Y, FIELD_X + room - x, h, &font_ter32b, text, color, LCD_BLACK);
    if (s->plate_known) {
        lcd_text_at(x + digits * BIG_ADV, UNIT_Y, TEXT_W, TEXT_H, &font_ter12b, "C", color, LCD_BLACK);
    }
    if (s->power_shown) {
        char now[6], max[6];

        put_watts(now, s->power_w);
        put_watts(max, s->power_max_w);
        lcd_fill(POWER_X, BIG_Y, POWER_W, POWER_Y - BIG_Y, LCD_BLACK);
        lcd_image(POWER_X, POWER_Y, POWER_ICON_W, POWER_ICON_H, power_heat_bits, LCD_WHITE, LCD_BLACK);
        lcd_fill(POWER_X, POWER_Y + POWER_ICON_H, POWER_ICON_W, TEXT_H + POWER_GAP - POWER_ICON_H, LCD_BLACK);
        lcd_fill(POWER_X + POWER_ICON_W, POWER_Y, POWER_ICON_GAP, TEXT_H + POWER_GAP, LCD_BLACK);
        lcd_text_at(POWER_TEXT_X, POWER_Y, POWER_TEXT_W, TEXT_H + POWER_GAP, &font_ter12b, now, LCD_WHITE, LCD_BLACK);
        lcd_image(POWER_X, POWER_Y + TEXT_H + POWER_GAP, POWER_ICON_W, POWER_ICON_H,
                  s->power_from_usb ? power_usb_bits : power_plug_bits, LCD_GREY, LCD_BLACK);
        lcd_fill(POWER_X, POWER_Y + TEXT_H + POWER_GAP + POWER_ICON_H, POWER_ICON_W,
                 BIG_Y + h - (POWER_Y + TEXT_H + POWER_GAP + POWER_ICON_H), LCD_BLACK);
        lcd_fill(POWER_X + POWER_ICON_W, POWER_Y + TEXT_H + POWER_GAP, POWER_ICON_GAP,
                 BIG_Y + h - (POWER_Y + TEXT_H + POWER_GAP), LCD_BLACK);
        lcd_text_at(POWER_TEXT_X, POWER_Y + TEXT_H + POWER_GAP, POWER_TEXT_W,
                    BIG_Y + h - (POWER_Y + TEXT_H + POWER_GAP), &font_ter12b, max, LCD_GREY, LCD_BLACK);
    }
}

/* Under the number of manual heating standing: where it is told to go, light blue, centred (docs/UI.md 5). */
static void field_set(const struct screen *s)
{
    static const char lead[] = "set to ";
    char text[16];
    char *p = text;
    unsigned w, x;

    for (unsigned i = 0; i < sizeof lead - 1u; i++) {
        *p++ = lead[i];
    }
    p = put_int(p, whole_c(s->set_dc));
    *p++ = 'C';
    *p = '\0';
    w = (unsigned)(p - text) * TEXT_W;
    if (w > FIELD_W) {
        w = FIELD_W;
    }
    x = FIELD_X + (FIELD_W - w) / 2u;
    lcd_fill(FIELD_X, LINE2_Y, x - FIELD_X, ZONE_Y + ZONE_H - LINE2_Y, LCD_BLACK);
    lcd_text_at(x, LINE2_Y, FIELD_X + FIELD_W - x, ZONE_Y + ZONE_H - LINE2_Y, &font_ter12b, text,
                LCD_CYAN, LCD_BLACK);
}

/* The pixel row of a temperature on the chart's axis: above the top or below the bottom it sits on the edge row. */
static unsigned chart_row(const struct screen_chart *c, int v)
{
    int span = c->hi - c->lo;

    if (span <= 0 || v >= c->hi) {
        return CHART_Y;
    }
    if (v <= c->lo) {
        return CHART_Y + CHART_H - 1u;
    }
    return CHART_Y + CHART_H - 1u - (unsigned)(((v - c->lo) * (int)(CHART_H - 1u) + span / 2) / span);
}

/*
 * The chart of docs/UI.md 4: the plan as a dotted light blue line, drawn in full from the first second, the measured
 * line solid white over it, and the grey time axis under them. A column of either curve is the run from this
 * sample's row to the next one's, so the line is unbroken wherever it climbs faster than a pixel a column.
 */
static void field_chart(const struct screen_chart *c)
{
    unsigned n = c->fact_n < SCREEN_CHART_COLS ? c->fact_n : SCREEN_CHART_COLS;
    unsigned prev = 0;

    lcd_fill(FIELD_X, CHART_Y, SCREEN_CHART_COLS, CHART_H, LCD_BLACK);
    for (unsigned i = 0; c->plan != 0 && i < SCREEN_CHART_COLS; i++) {
        unsigned y, next;

        if (c->plan[i] == SCREEN_PLAN_NONE) {
            continue;
        }
        y = chart_row(c, c->plan[i]);
        next = i + 1u < SCREEN_CHART_COLS && c->plan[i + 1u] != SCREEN_PLAN_NONE ? chart_row(c, c->plan[i + 1u]) : y;
        lcd_vline(FIELD_X + i, y, next, LCD_CYAN, true);
    }
    for (unsigned i = 0; i < n; i++) {
        unsigned at = (c->fact_head + SCREEN_CHART_COLS - n + i) % SCREEN_CHART_COLS;
        unsigned y = chart_row(c, c->fact[at]);

        if (i == 0) {
            lcd_fill(FIELD_X, y, 1u, 1u, LCD_WHITE);
        } else {
            lcd_vline(FIELD_X + i, prev, y, LCD_WHITE, false);
        }
        prev = y;
    }
    lcd_hline(FIELD_X, FIELD_X + SCREEN_CHART_COLS - 1u, CHART_AXIS_Y, LCD_GREY, false);
}

/* The rows of a list, the selected one inverted, and the scroll bar when there is more than a page (docs/UI.md 2). */
static void field_rows(const struct screen *s)
{
    for (unsigned r = 0; r < SCREEN_ROWS_SEEN; r++) {
        unsigned i = s->view + r;
        bool there = i < s->n_rows;
        bool bad = there && s->rows[i].bad;
        bool sel = there && (int)i == s->sel;
        uint16_t fg = sel ? LCD_BLACK : (bad ? LCD_RED : LCD_WHITE);
        uint16_t bg = sel ? (bad ? LCD_RED : LCD_WHITE) : LCD_BLACK;

        lcd_text_at(FIELD_X, ZONE_Y + r * ROW_H, ROW_W, ROW_H, &font_ter12b, there ? s->rows[i].text : "", fg, bg);
    }
    if (s->n_rows > SCREEN_ROWS_SEEN) {
        unsigned thumb = (SCROLL_H * SCREEN_ROWS_SEEN + s->n_rows / 2u) / s->n_rows;
        unsigned at = (SCROLL_H - thumb) * s->view / (s->n_rows - SCREEN_ROWS_SEEN);

        lcd_fill(SCROLL_X, ZONE_Y, SCROLL_W, SCROLL_H, LCD_GREY);
        lcd_fill(SCROLL_X, ZONE_Y + at, SCROLL_W, thumb, LCD_WHITE);
    } else {
        lcd_fill(SCROLL_X, ZONE_Y, SCROLL_W, SCROLL_H, LCD_BLACK);
    }
    /* The rows take 48 of the field's 56 rows of pixels; the rest of it is the field's own background. */
    lcd_fill(FIELD_X, ZONE_Y + SCREEN_ROWS_SEEN * ROW_H, FIELD_W, ZONE_H - SCREEN_ROWS_SEEN * ROW_H, LCD_BLACK);
}

/* The field of the disk mode: the USB trident in the middle of it, the rest of the field black. */
static void field_usb(void)
{
    unsigned x = FIELD_X + (FIELD_W - USB_W) / 2u;
    unsigned y = ZONE_Y + (ZONE_H - USB_H) / 2u;

    lcd_fill(FIELD_X, ZONE_Y, FIELD_W, y - ZONE_Y, LCD_BLACK);
    lcd_fill(FIELD_X, y + USB_H, FIELD_W, ZONE_Y + ZONE_H - (y + USB_H), LCD_BLACK);
    lcd_fill(FIELD_X, y, x - FIELD_X, USB_H, LCD_BLACK);
    lcd_fill(x + USB_W, y, FIELD_X + FIELD_W - (x + USB_W), USB_H, LCD_BLACK);
    lcd_image(x, y, USB_W, USB_H, usb_bits, LCD_WHITE, LCD_BLACK);
}

void screen_draw(const struct screen *s)
{
    uint8_t label[4];

    bar(TITLE_Y, s->title, s->title_right, s->title_color);
    labels(s, label);
    button_column(COL_L, label[0], label[1]);
    button_column(COL_R, label[3], label[2]);
    lcd_fill(SEP_L, ZONE_Y, SEP_W, ZONE_H, LCD_GREY);
    lcd_fill(SEP_R, ZONE_Y, SEP_W, ZONE_H, LCD_GREY);
    if (s->id == SCREEN_LIST || s->id == SCREEN_STEPS || s->id == SCREEN_SETTINGS ||
        s->id == SCREEN_PICK || s->id == SCREEN_PRESETS) {
        field_rows(s);
    } else if (s->id == SCREEN_DISK) {
        field_usb();
    } else if (s->chart != 0) {
        field_big(s, CHART_Y - BIG_Y);
        field_chart(s->chart);
    } else {
        field_big(s, LINE2_Y - BIG_Y);
        field_set(s);
    }
    bar(MSG_Y, s->msg, s->msg_right, s->msg_color);
}
