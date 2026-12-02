/*
 * The module in the socket and its temperatures, as the stock firmware V3.02 has them (docs/mhp50.md 5, 6):
 *   - a plate answers on the 1-Wire line PB12; its EEPROM holds the subtype's name, encrypted with a key made of the
 *     chip's ROM number (plate_eeprom_read 0x08016C58, plate_eeprom_key 0x0801AD50);
 *   - with no answer, an adapter is told by the voltage on PA3 with PB12 driven high (module_detect_step 0x08016174,
 *     its step 2; adapter_classify_id 0x0801D044);
 *   - the plate temperature is the thermocouple on PC5 by the subtype's line plus the module NTC on PA3
 *     (plate_tc_to_temp 0x0801B9AC, plate_ntc_temp 0x0801DD22, ntc_table_lookup 0x08013DDC), TempCalib 0;
 *   - an adapter's tip temperature is the thermocouple on PC5 by the class's quadratic polynomial plus the module NTC
 *     (adapter_tc_to_temp 0x0801BAAC), with PB12 and PA3 driven for each reading (module_lines_mode 0x08015A12).
 * The EEPROM gets reset pulses, Read ROM, Skip ROM and Read Memory: nothing that writes it. The stock goes on to
 * measure the heater resistance through PB13; that is left out.
 *
 * A detection takes tens of milliseconds, too long for the USB work on the W25Q64 to wait: board_idle() runs between
 * the 1-Wire bytes, where the line idles high and its timing has no upper limit, and through the adapter's settling
 * time. Interrupts are off only inside the timing-critical microseconds of a slot, so the USB interrupt is served.
 */

#include "module.h"
#include "adc.h"
#include "board.h"
#include "log.h"
#include "pd.h"
#include "settings.h"

#define PIN_OW              12              /* PB12 */
#define PIN_ID              3               /* PA3 */
#define LINES_SETTLE_MS     2u              /* module_lines_mode 0x08015A12 waits it after every change */

#define OW_READ_ROM         0x33u
#define OW_SKIP_ROM         0xCCu
#define OW_READ_MEMORY      0xF0u

#define EEPROM_NAME_WORDS   10u             /* the name: 10 halfwords from address 0, then its CRC in two halfwords */
#define EEPROM_READ_LEN     24u

#define ADAPTER_SETTLE_MS   40u             /* after module_lines_mode(LINES_ID), which waits 2 ms itself: step 2 of 42 */
#define SETTLE_STEP_US      100u
#define ADAPTER_READS       10u
#define ADAPTER_MATCHES     3u              /* in a row: a class; misses in a row: none */
#define ADAPTER_CODE_MAX    4000u           /* codes from it on are skipped */
#define ADAPTER_WINDOW      48u             /* a window is [base, base + 48] */

#define TC_OPEN_CODE        4000u           /* above it the stock reports 500.0 deg C */
#define TC_OPEN_DC          5000
#define TIP_FAULT_CODE      4001u           /* an adapter's PC5 from it on: an open sensor, as plate_tc_to_temp reads it */
/*
 * A tip below this is not a temperature but a dead sensor: a shorted PC5 near 0 puts the SA115 polynomial at -584 C.
 * -40 C is below any room and any plausible cold junction, so no real tip or NTC gets there.
 */
#define TIP_MIN_DC          (-400)
#define PLATE_CALIB_K       1000            /* (2800 - TempCalib) * 1000 / 2800, plate_set_calib 0x0801CF00 */

/* Module NTC on PA3 (0x0803D3D8 in the stock image): the code at T = i / 2 - 30 deg C, -30..125 deg C. */
#define NTC_COUNT           311u

static const uint16_t ntc_table[NTC_COUNT] = {
    4015, 4012, 4010, 4007, 4004, 4001, 3998, 3995, 3992, 3988, 3985, 3981, 3978, 3974,
    3971, 3967, 3963, 3959, 3955, 3950, 3946, 3941, 3937, 3932, 3927, 3922, 3917, 3912,
    3907, 3901, 3896, 3890, 3884, 3878, 3872, 3865, 3859, 3852, 3845, 3838, 3831, 3824,
    3817, 3809, 3802, 3794, 3786, 3777, 3769, 3760, 3752, 3742, 3733, 3724, 3715, 3705,
    3695, 3685, 3675, 3664, 3654, 3643, 3632, 3620, 3609, 3597, 3586, 3573, 3561, 3548,
    3536, 3523, 3510, 3496, 3483, 3469, 3456, 3441, 3427, 3412, 3398, 3382, 3367, 3351,
    3336, 3320, 3305, 3288, 3272, 3255, 3238, 3221, 3204, 3186, 3169, 3151, 3134, 3115,
    3097, 3078, 3059, 3040, 3022, 3003, 2984, 2964, 2944, 2924, 2904, 2884, 2864, 2843,
    2823, 2802, 2782, 2761, 2740, 2718, 2697, 2676, 2655, 2633, 2612, 2590, 2568, 2546,
    2525, 2503, 2481, 2459, 2437, 2414, 2392, 2370, 2348, 2326, 2304, 2282, 2260, 2237,
    2215, 2193, 2171, 2149, 2127, 2105, 2083, 2061, 2040, 2018, 1996, 1974, 1953, 1931,
    1910, 1889, 1868, 1847, 1826, 1805, 1784, 1763, 1743, 1722, 1702, 1681, 1661, 1641,
    1622, 1602, 1583, 1563, 1544, 1525, 1506, 1487, 1468, 1449, 1431, 1413, 1395, 1377,
    1359, 1341, 1324, 1307, 1290, 1273, 1257, 1240, 1223, 1207, 1191, 1175, 1160, 1144,
    1128, 1113, 1098, 1083, 1068, 1053, 1039, 1025, 1011,  997,  984,  970,  957,  943,
     930,  917,  904,  891,  879,  867,  855,  843,  831,  819,  808,  796,  785,  774,
     763,  752,  742,  731,  721,  711,  701,  691,  681,  671,  662,  652,  643,  634,
     625,  616,  608,  599,  591,  582,  574,  566,  558,  550,  542,  534,  527,  519,
     512,  505,  498,  491,  484,  477,  470,  463,  457,  450,  444,  438,  432,  426,
     420,  414,  408,  402,  397,  391,  386,  380,  375,  370,  365,  360,  355,  350,
     345,  340,  336,  331,  327,  322,  318,  313,  309,  305,  301,  297,  293,  289,
     285,  281,  277,  273,  270,  266,  263,  259,  256,  252,  249,  245,  242,  239,
     236,  233,  230,
};

/* The thermocouple line of plate_tc_to_temp: T_tc = (code - off) * k + c deg C. */
struct tc_line {
    int16_t off;
    float k, c;
};

static const struct tc_line tc_lines[] = {
    [PLATE_UNKNOWN] = { 143, 0.0885f, -3.1847f },
    [PLATE_BS50]    = { 143, 0.0885f, -3.1847f },
    [PLATE_AL50]    = { 128, 0.0917f, -5.965f },
    [PLATE_BS50_1]  = { 116, 0.0931f, -6.267f },
    [PLATE_AL50_1]  = { 143, 0.0978f, -5.088f },
    [PLATE_CP50]    = { 138, 0.096f, -4.4919f },
};

static const char *const plate_names[] = {
    [PLATE_BS50] = "BS50", [PLATE_AL50] = "AL50", [PLATE_BS50_1] = "BS50_1", [PLATE_AL50_1] = "AL50_1",
    [PLATE_CP50] = "CP50",
};

/* The windows of adapter_classify_id, in the order it tries them: SA115, SA210, SA245, then SA80. */
struct adapter_windows {
    uint8_t cls;
    uint8_t count;
    uint16_t base[4];
};

static const struct adapter_windows adapters[] = {
    { MODULE_SA115, 2, { 1275, 1807 } },
    { MODULE_SA210, 2, { 1383, 2046 } },
    { MODULE_SA245, 2, { 1513, 2349 } },
    { MODULE_SA80,  4, { 2768, 3368, 1668, 1865 } },
};

/*
 * adapter_tc_to_temp 0x0801BAAC: dx = (int16_t)(code - off), T = a2 * dx^2 + a1 * dx + a0 in 0.1 deg C, then the
 * module NTC. The stock's floats are kept as integers: a1 and a0 times 1000, a2 times 10^6, so the sum is in
 * 0.001 * 0.1 deg C. max_code is the top of the parabola: above it the reading falls while the tip gets hotter.
 */
struct tip_poly {
    int16_t off;
    int32_t a1, a2, a0;
    uint16_t max_code;
};

static const struct tip_poly tip_polys[] = {
    [MODULE_SA80]  = { 487, 1506,   -90, -35307, 4095 },
    [MODULE_SA115] = { 879, 5341, -1500,   +6420, 2659 },
    [MODULE_SA210] = { 877, 5336, -1400,   +2807, 2783 },
    [MODULE_SA245] = { 864, 1734,   -40, -59267, 4095 },
};

static const char *const adapter_names[] = {
    [MODULE_SA80] = "SA80", [MODULE_SA115] = "SA115", [MODULE_SA210] = "SA210", [MODULE_SA245] = "SA245",
};

/* ---- 1-Wire on PB12, the timing of the stock's routines ------------------------------------------------------ */

static void ow_line(bool high)
{
    if (high) {
        gpio_set(GPIOB, PIN_OW);
    } else {
        gpio_clear(GPIOB, PIN_OW);
    }
}

static bool ow_sense(void)
{
    return (GPIOB->INDR & (1u << PIN_OW)) != 0;
}

/*
 * ow_reset_presence 0x08024262: 500 us low, then the chip must pull the line low within 250 us and let it go before
 * 240 us more.
 *
 * Two kinds of interrupt would spoil a step. The short ones, SysTick and USB, are off where the length of a slot
 * decides the bit, a few microseconds at a time, because the USB interrupt must not wait longer (usb_irq_enable in
 * usb.h); elsewhere one of them only stretches a 2 us step counted below, against a presence of 60 us or more. The
 * long one is the USB PD tick, whose service of the chip takes a millisecond and more: inside a slot it would hold
 * the line past the 480 us a slave reads as a reset, and the name would come back with a bad CRC, which during a run
 * is a false "The plate was changed". So each byte and each presence check holds it out (pd_hold()), 500 us at a
 * time; the turned away tick runs in the gap right after, where the line idles high and nothing times it.
 */
static bool ow_reset(void)
{
    unsigned us = 0;

    ow_line(true);
    delay_us(20);
    ow_line(false);
    delay_us(500);
    pd_hold(true);
    ow_line(true);
    delay_us(2);
    while (ow_sense() && ow_sense()) {
        delay_us(2);
        us += 2u;
        if (us > 250u) {
            pd_hold(false);
            return false;
        }
    }
    for (us = 0; us <= 250u && !ow_sense(); us += 2u) {
        delay_us(2);
    }
    pd_hold(false);
    return us < 240u;
}

/* 0x08029C0C: LSB first, each bit 2 us low, 48 us at its value, 10 us high; interrupts off for the 2 us low. */
static void ow_write_byte(uint8_t v)
{
    pd_hold(true);
    for (unsigned i = 0; i < 8u; i++, v >>= 1) {
        __disable_irq();
        ow_line(false);
        delay_us(2);
        ow_line(v & 1u);
        __enable_irq();
        delay_us(48);
        ow_line(true);
        delay_us(10);
    }
    pd_hold(false);
}

/* 0x08023DFC: LSB first, each bit 2 us low, released, sampled 3 us later, 55 us to the next; interrupts off from the
 * low edge to the sample. */
static uint8_t ow_read_byte(void)
{
    uint8_t v = 0;

    pd_hold(true);
    for (unsigned i = 0; i < 8u; i++) {
        v >>= 1;
        __disable_irq();
        ow_line(false);
        delay_us(2);
        ow_line(true);
        delay_us(3);
        if (ow_sense()) {
            v |= 0x80u;
        }
        __enable_irq();
        delay_us(55);
    }
    pd_hold(false);
    return v;
}

/* ow_read_rom 0x0801BF9C */
static bool ow_read_rom(uint8_t rom[8])
{
    if (!ow_reset()) {
        return false;
    }
    board_idle();
    ow_write_byte(OW_READ_ROM);
    for (unsigned i = 0; i < 8u; i++) {
        board_idle();
        rom[i] = ow_read_byte();
    }
    return true;
}

/* ow_read_mem 0x0801BF60 through ow_select 0x08029C48: Skip ROM, Read Memory, the address low byte first. */
static bool ow_read_memory(uint16_t address, uint8_t *dst, unsigned n)
{
    if (!ow_reset()) {
        return false;
    }
    board_idle();
    ow_write_byte(OW_SKIP_ROM);
    board_idle();
    ow_write_byte(OW_READ_MEMORY);
    board_idle();
    ow_write_byte((uint8_t)address);
    board_idle();
    ow_write_byte((uint8_t)(address >> 8));
    while (n--) {
        board_idle();
        *dst++ = ow_read_byte();
    }
    return true;
}

/* ---- Module detection --------------------------------------------------------------------------------------- */

static bool str_eq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/*
 * plate_eeprom_read: the key is ROM bytes 6-7 XOR ((rom[5] << 3 | rom[1] << 7 | rom[0] << 11) AND bytes 2-3), every
 * halfword of the name and of its CRC is XOR the key, and the CRC unit's CRC-32 of the name's five words must match.
 * One try; the stock tries the key and the CRC four times each.
 */
static bool plate_read_name(char name[MODULE_NAME_LEN + 1u])
{
    uint8_t rom[8], mem[EEPROM_READ_LEN];
    uint16_t words[EEPROM_NAME_WORDS];

    if (!ow_read_rom(rom) || !ow_read_memory(0, mem, sizeof mem)) {
        return false;
    }

    uint16_t key = (uint16_t)((rom[6] | rom[7] << 8)
                              ^ (((rom[5] << 3) | (rom[1] << 7) | (rom[0] << 11)) & (rom[2] | rom[3] << 8)));
    uint32_t crc = (uint32_t)(uint16_t)((mem[20] | mem[21] << 8) ^ key)
                 | (uint32_t)(uint16_t)((mem[22] | mem[23] << 8) ^ key) << 16;

    for (unsigned i = 0; i < EEPROM_NAME_WORDS; i++) {
        words[i] = (uint16_t)((mem[2u * i] | mem[2u * i + 1u] << 8) ^ key);
    }
    CRC->CTLR = CRC_CTLR_RESET;
    for (unsigned i = 0; i < EEPROM_NAME_WORDS; i += 2u) {
        CRC->DATAR = words[i] | (uint32_t)words[i + 1u] << 16;
    }
    if (CRC->DATAR != crc) {
        return false;
    }
    for (unsigned i = 0; i < EEPROM_NAME_WORDS; i++) {
        name[2u * i] = (char)words[i];
        name[2u * i + 1u] = (char)(words[i] >> 8);
    }
    name[MODULE_NAME_LEN] = '\0';
    return true;
}

/* adapter_classify_id: with no class yet every window in order, with a class only its own. */
static uint8_t adapter_classify(uint16_t code, uint8_t previous)
{
    for (unsigned a = 0; a < sizeof adapters / sizeof adapters[0]; a++) {
        if (previous != MODULE_NONE && previous != adapters[a].cls) {
            continue;
        }
        for (unsigned w = 0; w < adapters[a].count; w++) {
            if ((uint32_t)code - adapters[a].base[w] <= ADAPTER_WINDOW) {
                return adapters[a].cls;
            }
        }
    }
    return MODULE_NONE;
}

/* The last code adapter_detect() read on PA3: what the log shows when nothing in the socket is recognised. */
static uint16_t adapter_code;

/* module_detect_step, step 2: PB12 driven high (module_lines_mode(4)), then single conversions of PA3. */
static uint8_t adapter_detect(void)
{
    uint8_t cls = MODULE_NONE;
    unsigned hits = 0, misses = 0;

    module_lines_mode(LINES_ID);
    for (unsigned i = 0; i < ADAPTER_SETTLE_MS * 1000u / SETTLE_STEP_US; i++) {
        delay_us(SETTLE_STEP_US);
        board_idle();
    }
    for (unsigned i = 0; i < ADAPTER_READS; i++) {
        uint16_t code = adc_read(ADC_CH_PA3);

        adapter_code = code;
        if (code >= ADAPTER_CODE_MAX) {
            continue;
        }
        cls = adapter_classify(code, cls);
        if (cls == MODULE_NONE) {
            hits = 0;
            if (++misses >= ADAPTER_MATCHES) {
                break;
            }
        } else {
            misses = 0;
            if (++hits >= ADAPTER_MATCHES) {
                return cls;
            }
        }
    }
    return MODULE_NONE;
}

static unsigned lines_mode;

/* module_lines_mode 0x08015A12 with pb12_drive 0x08014B04 and pa3_drive 0x08029958: the level is set before the pin's
 * mode changes, so a line never takes a level it was not told. */
void module_lines_mode(unsigned mode)
{
    bool pb12_open_drain = mode == LINES_REST;
    bool pb12_high = mode != LINES_NTC;
    bool pa3_driven = mode == LINES_RES || mode == LINES_TIP;
    bool pa3_high = mode == LINES_TIP;

    if (pb12_high) {
        gpio_set(GPIOB, PIN_OW);
    } else {
        gpio_clear(GPIOB, PIN_OW);
    }
    gpio_cfg(GPIOB, PIN_OW, pb12_open_drain ? GPIO_OUT_OD : GPIO_OUT_PP);
    if (pa3_driven) {
        if (pa3_high) {
            gpio_set(GPIOA, PIN_ID);
        } else {
            gpio_clear(GPIOA, PIN_ID);
        }
        gpio_cfg(GPIOA, PIN_ID, GPIO_OUT_PP);
    } else {
        gpio_cfg(GPIOA, PIN_ID, GPIO_ANALOG);
    }
    lines_mode = mode;
    delay_ms(LINES_SETTLE_MS);
}

unsigned module_lines_get(void)
{
    return lines_mode;
}

void module_init(void)
{
    RCC->AHBPCENR |= RCC_CRCEN;
    RCC->APB2PCENR |= RCC_IOPBEN;
    module_lines_mode(LINES_REST);
}

/*
 * A line of the log whenever what is in the socket changes, the empty socket included: over USB the log is the only
 * way to see which module the plate thinks it has, and a module that does not identify is told from an empty socket
 * only by the code adapter_detect() judged it by.
 */
static void log_module(const struct module *m)
{
    static uint8_t said_cls = 0xFFu;
    static uint8_t said_subtype;

    if (m->cls == said_cls && m->subtype == said_subtype) {
        return;
    }
    said_cls = m->cls;
    said_subtype = m->subtype;
    if (m->cls == MODULE_PLATE) {
        log_printf("module: plate %s\n", m->name_valid ? m->name : "with no name");
    } else if (m->cls != MODULE_NONE) {
        log_printf("module: %s\n", module_adapter_name(m->cls));
    } else {
        log_printf("module: none, PA3 %u with PB12 high\n", (unsigned)adapter_code);
    }
}

void module_detect(struct module *m)
{
    m->cls = MODULE_NONE;
    m->subtype = PLATE_UNKNOWN;
    m->name_valid = false;
    m->name[0] = '\0';

    module_lines_mode(LINES_REST);
    if (!ow_reset()) {
        m->cls = adapter_detect();
    } else {
        m->cls = MODULE_PLATE;
        m->name_valid = plate_read_name(m->name);
        for (uint8_t s = PLATE_BS50; m->name_valid && s <= PLATE_CP50; s++) {
            if (str_eq(plate_names[s], m->name)) {
                m->subtype = s;
            }
        }
    }
    log_module(m);
}

const char *module_adapter_name(uint8_t cls)
{
    return adapter_names[cls];
}

/*
 * ntc_table_lookup and plate_ntc_temp: an exact code gives its own temperature, a code between two entries the
 * straight line between them; the stock does it in float and truncates to 0.1 deg C, here it is the same fraction in
 * integers, C division truncating alike.
 */
int32_t module_ntc_dc(uint16_t code)
{
    if (code > ntc_table[0] || code < ntc_table[NTC_COUNT - 1u]) {
        return 0;
    }
    for (unsigned i = 0; i + 1u < NTC_COUNT; i++) {
        if (code == ntc_table[i]) {
            return (int32_t)(5u * i) - 300;
        }
        if (code > ntc_table[i + 1u]) {
            int32_t span = ntc_table[i] - ntc_table[i + 1u];

            return (((int32_t)(5u * (i + 1u)) - 300) * span - 5 * (code - ntc_table[i + 1u])) / span;
        }
    }
    return (int32_t)(5u * (NTC_COUNT - 1u)) - 300;
}

/* plate_temp_read 0x0801C1EC and plate_tc_to_temp, in float as the stock, plus the tip offset of the settings (0.1 C,
 * a term added to the result; the stock's TempCalib is a factor). Both the regulator and the screen read the plate here. */
int32_t module_plate_dc(uint8_t subtype, uint16_t code, int32_t ntc_dc)
{
    const struct tc_line *line = &tc_lines[subtype];

    if (code > TC_OPEN_CODE) {
        return TC_OPEN_DC;
    }

    int16_t tc_dc = (int16_t)(int32_t)(((float)((int32_t)code - line->off) * line->k + line->c) * 10.0f);

    return (int16_t)((PLATE_CALIB_K * (tc_dc + ntc_dc)) / 1000) + settings_get(SETTING_TIP_OFFSET_DC);
}

static enum tip_state adapter_state(uint8_t cls, uint16_t code)
{
    if (code >= TIP_FAULT_CODE) {
        return TIP_FAULT;
    }
    return code > tip_polys[cls].max_code ? TIP_ABOVE_PEAK : TIP_OK;
}

/* adapter_tc_to_temp 0x0801BAAC in integers, rounded to the nearest 0.1 deg C, plus the NTC as the cold junction and
 * the tip offset of the settings, as module_plate_dc adds it. */
static int32_t adapter_dc(uint8_t cls, uint16_t code, int32_t ntc_dc)
{
    const struct tip_poly *poly = &tip_polys[cls];

    if (adapter_state(cls, code) != TIP_OK) {
        return TC_OPEN_DC;
    }

    int32_t dx = (int16_t)((int32_t)code - poly->off);
    int64_t milli = (int64_t)poly->a1 * dx + (int64_t)poly->a2 * dx * dx / 1000 + poly->a0;
    int32_t poly_dc = (int32_t)((milli >= 0 ? milli + 500 : milli - 500) / 1000);

    return poly_dc + ntc_dc + settings_get(SETTING_TIP_OFFSET_DC);
}

void module_adapter_read(uint8_t cls, struct tip_reading *r)
{
    module_lines_mode(LINES_TIP);
    r->pc5 = adc_read_avg5(ADC_CH_PC5);
    module_lines_mode(LINES_NTC);
    r->ntc_dc = module_ntc_dc(adc_read_avg5(ADC_CH_PA3));
    r->state = adapter_state(cls, r->pc5);
    r->dc = adapter_dc(cls, r->pc5, r->ntc_dc);
    if (r->state == TIP_OK && r->dc < TIP_MIN_DC) {
        r->state = TIP_SHORT;
        r->dc = TC_OPEN_DC;
    }
}
