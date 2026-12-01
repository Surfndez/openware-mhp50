#include "settings.h"
#include <stdbool.h>
#include <stddef.h>
#include "flash.h"
#include "lcd.h"
#include "log.h"
#include "mhp50.h"

#ifndef PAGE_ADDR                           /* a host build (tools/proto) points it at a buffer of its own */
#define PAGE_ADDR           (APP_END - FLASH_PAGE_SIZE)
#endif
#define PAGE_MAGIC          0x53544D48u     /* "HMTS" */
#define PAGE_VERSION        1u
#define DC_POWER_W_DEFAULT  90              /* DC_PwrMax, the stock's default */

/* The values are stored in an even number of 16-bit places, the last one 0 when SETTING_COUNT is odd. */
#define SETTING_VALUES      (SETTING_COUNT + (SETTING_COUNT & 1u))

/* The stored page: the sum is that of all the 32-bit words before it. A change of SETTING_COUNT makes a page that an
 * older firmware wrote fail the count check in settings_load(), so the defaults come back; that is wanted, there is
 * no migration. */
struct page {
    uint32_t magic;
    uint16_t version;
    uint16_t count;
    int16_t value[SETTING_VALUES];
    uint32_t sum;
};

/* A padded struct would put pad bytes into the sum from uninitialised stack: the page would then never compare equal
 * and settings_save() would erase and write it on every leave. */
_Static_assert(sizeof(struct page) == 12u + 2u * SETTING_VALUES, "struct page has padding");

struct setting_info {
    const char *name;
    int16_t min, max, step, def;
};

static const struct setting_info infos[SETTING_COUNT] = {
    [SETTING_BACKLIGHT]     = { "Backlight",  1,    9,   1, LCD_BACKLIGHT_DEFAULT },
    [SETTING_BEEP]          = { "Beep",       0,    1,   1, 1 },
    [SETTING_DC_POWER_W]    = { "DC power",   36,   150, 1, DC_POWER_W_DEFAULT },
    [SETTING_PD_POWER_W]    = { "PD power",   0,    140, 1, 0 },
    [SETTING_TIP_OFFSET_DC] = { "Tip offset", -200, 200, 5, 0 },
    [SETTING_TILT]          = { "Tilt",       0,    1,   1, 1 },
    [SETTING_PRESET_1]      = { "Preset 1",   500,  3500, 50, 1000 },
    [SETTING_PRESET_2]      = { "Preset 2",   500,  3500, 50, 1500 },
    [SETTING_PRESET_3]      = { "Preset 3",   500,  3500, 50, 2150 },
    [SETTING_PRESET_4]      = { "Preset 4",   500,  3500, 50, 2450 },
};

static int16_t values[SETTING_COUNT];

static int16_t clamp(uint8_t s, int16_t v)
{
    return v < infos[s].min ? infos[s].min : v > infos[s].max ? infos[s].max : v;
}

/* Only the backlight needs a push; the heater and main.c read the value when they need it. */
static void apply(uint8_t s)
{
    if (s == SETTING_BACKLIGHT) {
        lcd_backlight((uint8_t)values[s]);
    }
}

static uint32_t page_sum(const struct page *p)
{
    const uint32_t *w = (const uint32_t *)p;
    uint32_t sum = 0;

    for (unsigned i = 0; i < offsetof(struct page, sum) / 4u; i++) {
        sum += w[i];
    }
    return sum;
}

void settings_load(void)
{
    const struct page *p = (const struct page *)PAGE_ADDR;
    bool good = p->magic == PAGE_MAGIC && p->version == PAGE_VERSION && p->count == SETTING_COUNT &&
                p->sum == page_sum(p);

    for (uint8_t s = 0; s < SETTING_COUNT; s++) {
        values[s] = good ? clamp(s, p->value[s]) : infos[s].def;
        apply(s);
    }
}

int16_t settings_get(uint8_t s)
{
    return values[s];
}

void settings_set(uint8_t s, int16_t v)
{
    v = clamp(s, v);
    if (v == values[s]) {
        return;
    }
    values[s] = v;
    apply(s);
}

int16_t settings_min(uint8_t s)
{
    return infos[s].min;
}

int16_t settings_max(uint8_t s)
{
    return infos[s].max;
}

int16_t settings_step(uint8_t s)
{
    return infos[s].step;
}

const char *settings_name(uint8_t s)
{
    return infos[s].name;
}

static char *put_str(char *out, const char *s)
{
    while (*s != '\0') {
        *out++ = *s++;
    }
    *out = '\0';
    return out;
}

static char *put_uint(char *out, unsigned v)
{
    char digits[5];
    unsigned n = 0;

    do {
        digits[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0);
    while (n != 0) {
        *out++ = digits[--n];
    }
    *out = '\0';
    return out;
}

char *settings_value(uint8_t s, char *out)
{
    int16_t v = values[s];

    switch (s) {
    case SETTING_BEEP:
    case SETTING_TILT:
        return put_str(out, v != 0 ? "on" : "off");
    case SETTING_DC_POWER_W:
    case SETTING_PD_POWER_W:
        return put_str(put_uint(out, (unsigned)v), " W");
    case SETTING_TIP_OFFSET_DC: {
        unsigned a = (unsigned)(v < 0 ? -v : v);

        if (v < 0) {
            *out++ = '-';
        }
        out = put_uint(out, a / 10u);
        *out++ = '.';
        out = put_uint(out, a % 10u);
        return put_str(out, " C");
    }
    case SETTING_PRESET_1:
    case SETTING_PRESET_2:
    case SETTING_PRESET_3:
    case SETTING_PRESET_4:
        return put_str(put_uint(out, (unsigned)(v + 5) / 10u), " C");
    default:
        return put_uint(out, (unsigned)v);
    }
}

void settings_save(void)
{
    struct page p = { 0 };
    const uint32_t *stored = (const uint32_t *)PAGE_ADDR;
    const uint32_t *w = (const uint32_t *)&p;
    bool same = true;

    p.magic = PAGE_MAGIC;
    p.version = PAGE_VERSION;
    p.count = SETTING_COUNT;
    for (uint8_t s = 0; s < SETTING_COUNT; s++) {
        p.value[s] = values[s];
    }
    p.sum = page_sum(&p);
    for (unsigned i = 0; i < sizeof p / 4u; i++) {
        same = same && stored[i] == w[i];
    }
    if (same) {
        return;                             /* the page already says this: no erase, no wear */
    }
    if (!flash_erase_page(PAGE_ADDR) || !flash_write(PAGE_ADDR, (const uint8_t *)&p, sizeof p)) {
        log_printf("settings: the page did not write\n");
    }
}
