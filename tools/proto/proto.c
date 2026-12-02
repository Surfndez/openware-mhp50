/*
 * The plate's interface in a browser: make emulator.
 *
 * emcc builds the firmware's own interface for WebAssembly -- fw/app/main.c (what each press does and every word on
 * the glass), fw/app/screen.c and fw/app/lcd.c (the drawing), fw/app/fonts.c, fw/app/chart.c, fw/app/profile.c and
 * fw/app/settings.c -- and this file puts a stub plate under it, the way tools/screens/screens.c puts a stub panel
 * under the drawing code for make screens. Nothing of the interface lives here or in the page: proto_press() and
 * proto_button() hand the firmware a press, proto_step() gives it milliseconds, and proto_framebuffer() gives back
 * the pixels the plate would have pushed to its glass, the colour of its LED (proto_led) and the temperature its
 * plate has reached (proto_plate_dc). What the page does besides that is the drawing of the plate and the clock.
 *
 * fw/app/main.c is included as text, not linked, because everything the interface is made of is static in it. Its
 * main() is renamed fw_main() and runs once: its own init runs, and the first pass of its loop leaves it through the
 * longjmp in pd_poll() below. From then on proto_step() runs the passes of that loop itself, in pass() below, which
 * is the one piece of main.c this file repeats -- a browser cannot return from a for (;;) and WebAssembly has no
 * coroutine to leave one in.
 *
 * What the stub plate says, each stub below saying where it stops being true: a BS50 plate in the socket, the DC
 * jack at 26 V, no USB PD, a tilt sensor that answers, no protection that ever trips, and a plate temperature from
 * an inertial model that answers the heater and the fan. The disk holds the .gcode files of profiles/, read by the
 * real fw/app/profile.c, plus one file that does not parse. There is no host, no volume and no run log.
 */

#include <dirent.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include <emscripten.h>

#include "../../fw/app/adc.h"
#include "../../fw/app/buttons.h"
#include "../../fw/app/chart.h"
#include "../../fw/app/disk.h"
#include "../../fw/app/fan.h"
#include "../../fw/app/heater.h"
#include "../../fw/app/lcd.h"
#include "../../fw/app/led.h"
#include "../../fw/app/module.h"
#include "../../fw/app/msc.h"
#include "../../fw/app/pd.h"
#include "../../fw/app/profile.h"
#include "../../fw/app/regulator.h"
#include "../../fw/app/runlog.h"
#include "../../fw/app/scpi.h"
#include "../../fw/app/screen.h"
#include "../../fw/app/settings.h"
#include "../../fw/app/spi.h"
#include "../../fw/app/tilt.h"
#include "board.h"
#include "flash.h"
#include "log.h"
#include "mhp50.h"
#include "usb.h"

/* The room the plate stands in, 0.1 C: where the model starts and the temperature it falls back to. */
#define AMBIENT_DC          240

/* The plate the model answers with, as the stock would read it out of its EEPROM. */
#define PLATE_NAME          "BS50"

/* The input the stub plate is fed from: the DC jack of a 26 V adapter (heater.h, regulator.h). */
#define VIN_MV              26000u

/* The files of the plate's disk: profiles/ and tools/proto/, embedded in the page by emcc --embed-file. */
#define DISK_DIR            "/gcode"

/* ---- the panel ----------------------------------------------------------------------------------
 *
 * The same stub as tools/screens/screens.c: it reads the ST7735 command stream fw/app/lcd.c writes -- CASET, RASET,
 * RAMWR and the pixels -- and keeps them in a frame buffer the page blits. RGB565, as they go out on the wire.
 */

#define ST_CASET            0x2Au
#define ST_RASET            0x2Bu
#define ST_RAMWR            0x2Cu
#define PIN_DC              5                   /* PD5, as lcd.c drives it */

/*
 * The first pixel of the glass in the panel's own memory. lcd_init() reads the factory block of the bootloader for
 * the panel revision, finds nothing to decode here as it finds nothing on a plate whose block is unreadable, and
 * takes the offsets the bootloader itself uses for the narrow panels (fw/app/lcd.c): every window it sets is moved
 * by them, so the picture of the glass starts there. make screens does not meet this, because it never calls
 * lcd_init().
 */
#define PANEL_X0            1u
#define PANEL_Y0            26u

static uint16_t fb[LCD_WIDTH * LCD_HEIGHT];
static uint32_t fb_version;                     /* raised by every pixel written: the page blits when it changes */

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

/* The vector table and the RAM that survives a reset, which the firmware reads: mhp50.h declares both. */
const uintptr_t vectors[16] = { [VECTOR_MAGIC_WORD] = IMAGE_MAGIC };
volatile struct noinit noinit;

/*
 * The level of D/C: gpio_set() and gpio_clear() of board.h leave their bit in BSHR and BCR of the stub port, and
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
    static unsigned n;                          /* parameter bytes of this command so far */
    static unsigned x0, x1, y0, y1, x, y;
    static uint16_t pixel;

    if (!dc_level()) {
        cmd = out;
        n = 0;
        if (cmd == ST_RAMWR) {                  /* the pixels start at the top left of the window */
            x = x0;
            y = y0;
        }
        return 0;
    }
    if (cmd == ST_CASET || cmd == ST_RASET) {
        if (n < sizeof param) {
            param[n++] = out;
        }
        if (n == sizeof param) {                /* start high, start low, end high, end low */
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
        return 0;                               /* an init command: the panel's own setup, nothing to paint */
    }
    pixel = (uint16_t)(pixel << 8 | out);
    if (++n % 2u != 0u) {
        return 0;                               /* the low byte of this pixel is still to come */
    }
    if (x - PANEL_X0 < LCD_WIDTH && y - PANEL_Y0 < LCD_HEIGHT) {
        fb[(y - PANEL_Y0) * LCD_WIDTH + (x - PANEL_X0)] = pixel;
        fb_version++;
    }
    if (++x > x1) {                             /* the window wraps at its edges, as the ST7735 does */
        x = x0;
        if (++y > y1) {
            y = y0;
        }
    }
    return 0;
}

void spi1_init(void)
{
}

void w25q_read(uint32_t address, uint8_t *dst, uint16_t len)
{
    (void)address;
    memset(dst, 0, len);
}

bool w25q_write_block(uint32_t address, const uint8_t *data)
{
    (void)address;
    (void)data;
    return false;
}

bool w25q_erase_block(uint32_t address)
{
    (void)address;
    return false;
}

bool w25q_program_page(uint32_t address, const uint8_t *data)
{
    (void)address;
    (void)data;
    return false;
}

/* ---- the log ------------------------------------------------------------------------------------
 *
 * The firmware's log, which is the only way to see the glass over USB (tools/mhp50.py log), goes to the page
 * instead of the ring in the noinit RAM: the text is the firmware's own, log.c's formatting is the C library's here.
 */

#define LOG_ROOM            (64u * 1024u)

static char log_text[LOG_ROOM];
static unsigned log_len;                        /* bytes in log_text */
static unsigned log_read;                       /* bytes the page has taken */

void log_init(void)
{
    noinit.log.magic = LOG_MAGIC;
    noinit.log.head = 0;
}

void log_printf(const char *fmt, ...)
{
    va_list ap;
    char line[256];
    int n;

    va_start(ap, fmt);
    n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }
    if (log_len + (unsigned)n >= LOG_ROOM) {    /* the page is behind: drop what it has read, then the oldest */
        memmove(log_text, log_text + log_read, log_len - log_read);
        log_len -= log_read;
        log_read = 0;
        if (log_len + (unsigned)n >= LOG_ROOM) {
            log_len = 0;
        }
    }
    memcpy(log_text + log_len, line, (unsigned)n);
    log_len += (unsigned)n;
    noinit.log.head += (unsigned)n;             /* runlog.c reads it; the run's own file is not kept here */
}

/* ---- the plate -----------------------------------------------------------------------------------
 *
 * The temperature the heater gets back. One inertial model, with the constants tools/screens/screens.c draws its
 * pictures with: the plate climbs no faster than a degree and a half a second, slower the hotter it is, and loses
 * heat to the room the faster the fan runs. The regulator is a stub, so the model chases its target directly: what
 * the screens show is the lag of a plate, not the behaviour of the stock's PID.
 */

#define MODEL_RATE_C_S      1.5                 /* the fastest the plate climbs, C/s, at room temperature */
#define MODEL_LOSS          0.0015              /* heat lost to the room each second, per degree above it */
#define MODEL_FAN_LOSS      2.0                 /* the fan at 100 % adds this much of that loss again */
#define MODEL_GAIN          0.6                 /* how hard the heater goes for the target */

static double plate_c = AMBIENT_DC / 10.0;
static int16_t target_dc;                       /* what the regulator was told to hold */
static bool reg_active, reg_on;
static uint8_t fan_pct;

static void model_ms(void)
{
    double loss = MODEL_LOSS * (1.0 + MODEL_FAN_LOSS * fan_pct / 100.0) * (plate_c - AMBIENT_DC / 10.0);
    double rate = MODEL_RATE_C_S * (1.0 - (plate_c - AMBIENT_DC / 10.0) / 600.0);
    double p = 0;

    if (reg_active && reg_on) {
        p = MODEL_GAIN * (target_dc / 10.0 - plate_c) + loss;
        p = p < 0 ? 0 : (p > rate + loss ? rate + loss : p);
    }
    plate_c += (p - loss) / 1000.0;
}

/* ---- the modules, the sensors and the power -------------------------------------------------------- */

void adc_init(void)
{
}

int16_t adc_offset(void)
{
    return 0;
}

/*
 * Codes of the channels, for the sensor line of the log. They are invented: the prototype hands the firmware the
 * temperatures themselves (module_plate_dc, module_ntc_dc below), not the amplifier codes they come from.
 */
uint16_t adc_read(unsigned channel)
{
    switch (channel) {
    case ADC_CH_PA2: return 10u;                                    /* USB-C, nothing on it */
    case ADC_CH_PA3: return 1800u;                                  /* the module NTC */
    case ADC_CH_PC3: return 3100u;                                  /* the DC jack */
    case ADC_CH_PC5: return (uint16_t)(plate_c * 8.0);              /* the plate thermocouple */
    case ADC_CH_PB0: return 1500u;                                  /* the heater resistance amplifier */
    default:         return 0;
    }
}

uint16_t adc_read_avg5(unsigned channel)
{
    return adc_read(channel);
}

int32_t adc_mcu_temp_c(void)
{
    return 38;
}

void module_init(void)
{
}

/* There is no adapter in the model: the socket always holds a plate, so these are only here to link. */
void module_lines_mode(unsigned mode)
{
    (void)mode;
}

unsigned module_lines_get(void)
{
    return LINES_REST;
}

void module_adapter_read(uint8_t cls, struct tip_reading *r)
{
    (void)cls;
    *r = (struct tip_reading){ .state = TIP_FAULT, .dc = 5000 };
}

void module_detect(struct module *m)
{
    *m = (struct module){ .cls = MODULE_PLATE, .subtype = PLATE_BS50, .name_valid = true };
    memcpy(m->name, PLATE_NAME, sizeof PLATE_NAME);
}

const char *module_adapter_name(uint8_t cls)
{
    static const char *const names[] = { "SA80", "SA115", "SA210", "SA245" };

    return cls >= MODULE_SA80 && cls <= MODULE_SA245 ? names[cls - MODULE_SA80] : "";
}

/* The body of the module: it follows the plate at a distance, the way the real NTC does. */
int32_t module_ntc_dc(uint16_t code)
{
    (void)code;
    return AMBIENT_DC + (int32_t)((plate_c * 10.0 - AMBIENT_DC) * 0.12);
}

/* The model, with the tip offset of the settings added to it, as fw/app/module.c adds it. */
int32_t module_plate_dc(uint8_t subtype, uint16_t code, int32_t ntc_dc)
{
    (void)subtype;
    (void)code;
    (void)ntc_dc;
    return (int32_t)(plate_c * 10.0 + 0.5) + settings_get(SETTING_TIP_OFFSET_DC);
}

void heater_init(void)
{
    log_printf("power: DC jack, %lu mV\n", (unsigned long)VIN_MV);
}

unsigned heater_source(void)
{
    return SOURCE_DC;
}

bool heater_input_can_heat(void)
{
    return true;                                /* the DC jack always can */
}

void heater_check_input(void)
{
}

uint32_t heater_vin_mv(void)
{
    return VIN_MV;
}

void heater_tick_1ms(void)
{
}

void heater_off(void)
{
}

enum heater_phase heater_phase(void)
{
    return HEATER_IDLE;
}

uint16_t heater_resistance(void)
{
    return 450u;                                /* 4.50 ohm: a plate that is seated */
}

uint8_t heater_duty_pct(void)
{
    return 0;
}

/* The watts of a burst of the model: full power while it heats, as the model knows no duty limit. */
uint32_t heater_power_w(void)
{
    return VIN_MV * VIN_MV / (10000u * heater_resistance());
}

uint32_t heater_power_limit_w(uint8_t cls)
{
    (void)cls;
    return (uint32_t)settings_get(SETTING_DC_POWER_W);
}

uint16_t heater_rmeas_idle(void)
{
    return heater_resistance();
}

void heater_begin(uint32_t vin_mv, uint8_t cls)
{
    (void)vin_mv;
    (void)cls;
}

void heater_request_vin_sampling(void)
{
}

void heater_forget_vin_peak(void)
{
}

void heater_vin_sampling(uint32_t now_ms)
{
    (void)now_ms;
}

void heater_burst(uint32_t ms)
{
    (void)ms;
}

void heater_cut(void)
{
}

bool heater_rmeas_step(uint32_t now_ms)
{
    (void)now_ms;
    return true;
}

bool pd_init(void)
{
    return false;
}

void pd_start(void)
{
}

void pd_hold(bool on)
{
    (void)on;
}

bool pd_contract(uint32_t *mv, uint32_t *ma)
{
    (void)mv;
    (void)ma;
    return false;                               /* nothing on USB-C: the plate heats from the DC jack */
}

bool tilt_init(void)
{
    return true;
}

bool tilt_read(int16_t xyz[3])
{
    xyz[0] = 0;
    xyz[1] = 0;
    xyz[2] = 1024;                              /* flat on the desk, one g down */
    return true;
}

void tilt_restart(void)
{
}

enum tilt_state tilt_check(void)
{
    return TILT_OK;
}

/*
 * The regulator and its protections. The model above does the heating, so this only remembers the target and
 * whether the heater is armed; no protection ever trips, so the fault screens of docs/UI.md 5 are not reachable
 * here (make screens draws them).
 */
enum regulator_fault regulator_start(const struct module *m, uint32_t now_ms)
{
    (void)m;
    (void)now_ms;
    reg_active = true;
    reg_on = true;
    return REGULATOR_OK;
}

void regulator_stop(void)
{
    reg_active = false;
    reg_on = false;
}

bool regulator_active(void)
{
    return reg_active;
}

void regulator_set_target(int16_t dc, bool boost, bool cut)
{
    (void)boost;
    (void)cut;
    target_dc = dc;
}

void regulator_enable(bool on)
{
    reg_on = on;
}

void regulator_tick(uint32_t now_ms)
{
    (void)now_ms;
}

enum regulator_fault regulator_check(uint32_t now_ms)
{
    (void)now_ms;
    return REGULATOR_OK;
}

bool regulator_tip(struct tip_reading *r)
{
    (void)r;
    return false;                               /* no adapter is ever regulated here */
}

uint8_t regulator_output_pct(void)
{
    return reg_active && reg_on ? 50u : 0u;
}

/* ---- the fan, the LED and the buzzer -------------------------------------------------------------- */

void fan_init(uint32_t now_ms)
{
    (void)now_ms;
}

void fan_set(uint8_t pct)
{
    fan_pct = pct > 100u ? 100u : pct;          /* the model cools the faster for it */
}

uint32_t fan_rpm(uint32_t now_ms)
{
    (void)now_ms;
    return fan_pct * 60u;
}

uint8_t fan_auto_pct(int32_t ntc_dc)
{
    int32_t c = ntc_dc / 10;                    /* fan_by_temp 0x0801BCC0, as fw/app/fan.c has it */

    if (c < 50) {
        return 0;
    }
    if (c > 70) {
        return 95u;
    }
    return (uint8_t)((c - 50) * 65 / 20 + 30);
}

static uint32_t led_rgb;                        /* what the LED was last told to show, 0x00RRGGBB; 0 is off */

void led_init(void)
{
}

void led_set(uint8_t r, uint8_t g, uint8_t b)
{
    led_rgb = (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

void beep(void)
{
}

/* ---- the two buttons ----------------------------------------------------------------------------
 *
 * fw/app/buttons.c reads PC8 and PC9 through two instructions WebAssembly has not got (the mask of the interrupts
 * around its queue), so the state machine it reads those pins with is repeated here, with the timings it has: a read
 * every 15 ms, a press counted once two reads have seen it, and a hold reported at 700 ms while the button is still
 * down. The page only says which button is down, as a finger does.
 */

#define POLL_MS             15u
#define LONG_MS             700u

enum button_state { UP, DOWN, LONG_SENT };

static struct button {
    bool down;                                  /* what the page says the finger does */
    uint8_t short_event, long_event;
    uint8_t state;
    uint32_t down_ms;
} button[2] = {
    { false, BUTTON_A_SHORT, BUTTON_A_LONG, UP, 0 },
    { false, BUTTON_B_SHORT, BUTTON_B_LONG, UP, 0 },
};

#define QUEUE_LEN           8u
static uint8_t queue[QUEUE_LEN];
static uint8_t q_head, q_tail;
static uint32_t next_poll_ms;

void buttons_init(void)
{
}

static void add_pending(uint8_t events)
{
    for (uint8_t bit = BUTTON_A_SHORT; bit <= BUTTON_B_LONG; bit = (uint8_t)(bit << 1)) {
        uint8_t next = (uint8_t)((q_head + 1u) % QUEUE_LEN);

        if ((events & bit) != 0 && next != q_tail) {
            queue[q_head] = bit;
            q_head = next;
        }
    }
}

static uint8_t button_step(struct button *b, uint32_t now_ms)
{
    uint32_t held_ms = now_ms - b->down_ms;

    if (b->down) {
        if (b->state == UP) {
            b->state = DOWN;
            b->down_ms = now_ms;
        } else if (b->state == DOWN && held_ms > LONG_MS) {
            b->state = LONG_SENT;
            return b->long_event;
        }
        return 0;
    }
    uint8_t event = (b->state == DOWN && held_ms > POLL_MS) ? b->short_event : 0;

    b->state = UP;
    return event;
}

void buttons_tick(uint32_t now_ms)
{
    uint8_t events = 0;

    if ((int32_t)(now_ms - next_poll_ms) < 0) {
        return;
    }
    next_poll_ms = now_ms + POLL_MS;
    for (unsigned i = 0; i < 2u; i++) {
        events |= button_step(&button[i], now_ms);
    }
    add_pending(events);
}

void buttons_inject(uint8_t events)
{
    add_pending(events);
}

uint8_t buttons_take(void)
{
    uint8_t event = 0;

    if (q_tail != q_head) {
        event = queue[q_tail];
        q_tail = (uint8_t)((q_tail + 1u) % QUEUE_LEN);
    }
    return event;
}

/* ---- the disk -----------------------------------------------------------------------------------
 *
 * The .gcode files emcc embedded in the page, listed and parsed the way fw/app/disk.c lists and parses the files of
 * the W25Q64 volume: the real fw/app/profile.c reads them, so the list, the summaries and the rows of steps are the
 * ones the plate would show for these very files. FatFs, the volume and everything that writes it are not here.
 */

static struct disk_file files[DISK_MAX_FILES];
static unsigned n_files;
static char text[PROFILE_MAX_TEXT];
static struct profile scan_prof;

/*
 * The name each file is opened by. On the plate that is the 8.3 name FatFs gives (disk_file.open_name), because the
 * volume is FAT; the files here have long names only, so they are kept whole and apart.
 */
static char paths[DISK_MAX_FILES][256];

static bool is_gcode(const char *name)
{
    size_t n = strlen(name);

    return n > 6u && strcasecmp(name + n - 6u, ".gcode") == 0;
}

/* The file's text into text[]; its length, or 0 when it cannot be read. */
static unsigned read_text(const char *name)
{
    char path[512];
    FILE *f;
    size_t n;

    snprintf(path, sizeof path, DISK_DIR "/%s", name);
    f = fopen(path, "rb");
    if (f == NULL) {
        return 0;
    }
    n = fread(text, 1u, sizeof text, f);
    fclose(f);
    return (unsigned)n;
}

static void copy_text(char *dst, unsigned size, const char *src)
{
    unsigned i;

    for (i = 0; i + 1u < size && src[i] != '\0'; i++) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

void disk_scan(void)
{
    char names[DISK_MAX_FILES][256];
    unsigned seen = 0;
    DIR *d = opendir(DISK_DIR);
    const struct dirent *e;

    n_files = 0;
    if (d == NULL) {
        log_printf("disk: mount error %u\n", 3u);
        return;
    }
    while ((e = readdir(d)) != NULL && seen < DISK_MAX_FILES) {
        if (e->d_type == DT_DIR || !is_gcode(e->d_name) || (e->d_name[0] == '.' && e->d_name[1] == '_')) {
            continue;
        }
        copy_text(names[seen], sizeof names[seen], e->d_name);
        seen++;
    }
    closedir(d);
    /* A volume gives its directory in its own order; this one is sorted, so the list is the same every run. */
    for (unsigned i = 1; i < seen; i++) {
        char hold[256];
        unsigned j = i;

        copy_text(hold, sizeof hold, names[i]);
        for (; j > 0 && strcmp(names[j - 1u], hold) > 0; j--) {
            copy_text(names[j], sizeof names[j], names[j - 1u]);
        }
        copy_text(names[j], sizeof names[j], hold);
    }
    for (unsigned i = 0; i < seen; i++) {
        struct disk_file *f = &files[n_files];
        unsigned len = read_text(names[i]);
        bool valid;

        log_printf("gcode %s, %lu B\n", names[i], (unsigned long)len);
        scan_prof.err_line = 0;
        valid = len != 0 && profile_parse(text, len, &scan_prof);
        copy_text(paths[n_files], sizeof paths[0], names[i]);
        copy_text(f->name, sizeof f->name, names[i]);
        copy_text(f->open_name, sizeof f->open_name, names[i]);
        f->valid = valid;
        f->err_line = valid ? 0 : scan_prof.err_line;
        copy_text(f->title, sizeof f->title, valid ? scan_prof.name : "");
        n_files++;
    }
    log_printf("disk: %u gcode files\n", seen);
}

unsigned disk_count(void)
{
    return n_files;
}

const struct disk_file *disk_file(unsigned index)
{
    return &files[index];
}

bool disk_load(unsigned index, struct profile *p)
{
    unsigned len;

    p->err_line = 0;
    if (index >= n_files) {
        return false;
    }
    len = read_text(paths[index]);
    if (len == 0) {
        log_printf("disk: cannot read %s\n", paths[index]);
        return false;
    }
    return profile_parse(text, len, p);
}

bool disk_runlog_alloc(uint32_t size, uint32_t *flash)
{
    (void)size;
    (void)flash;
    return false;
}

bool disk_runlog_trim(uint32_t size)
{
    (void)size;
    return false;
}

/* Nothing writes the disk here: there is no command channel to ask for it. */
uint32_t disk_writes(void)
{
    return 0;
}

/* The log of a run goes onto the plate's own disk; in the browser the page shows the log itself. */
void runlog_begin(uint32_t log_from)
{
    (void)log_from;
}

void runlog_poll(void)
{
}

void runlog_end(void)
{
}

/* ---- USB ----------------------------------------------------------------------------------------
 *
 * There is no host here: the serial port, the command channel of scpi.h and the disk the plate shows a computer are
 * not in the prototype. The disk mode is still a screen one enters and leaves, because that is the interface.
 */

void scpi_poll(void)
{
}

/* No radio either: the phone app talks to the plate, not to the prototype. */
void ble_init(void)
{
}

void ble_poll(void)
{
}

const uint8_t msc_config_descr[1] = { 0 };

void msc_configured(void)
{
}

bool msc_class_request(const struct usb_setup *s, uint8_t *reply, uint16_t *len)
{
    (void)s;
    (void)reply;
    (void)len;
    return false;
}

void msc_transfer_done(uint8_t ep)
{
    (void)ep;
}

void msc_halt_cleared(uint8_t ep)
{
    (void)ep;
}

void msc_work(void)
{
}

uint32_t msc_blocks_written(void)
{
    return 0;
}

void msc_medium_changed(void)
{
}

void msc_present(bool on)
{
    log_printf("msc: the medium is %s\n", on ? "there" : "gone");
}

void usb_init(void)
{
}

void usb_poll(void)
{
}

void usb_serial_poll(void)
{
}

void usb_irq_enable(void)
{
}

uint32_t usb_lock(void)
{
    return 0;
}

void usb_unlock(uint32_t lock)
{
    (void)lock;
}

void usb_ep_open(uint8_t ep)
{
    (void)ep;
}

void usb_ep_send(uint8_t ep, const uint8_t *data, uint16_t len)
{
    (void)ep;
    (void)data;
    (void)len;
}

void usb_ep_receive(uint8_t ep)
{
    (void)ep;
}

uint16_t usb_ep_read(uint8_t ep, uint8_t *data)
{
    (void)ep;
    (void)data;
    return 0;
}

void usb_ep_stall(uint8_t ep)
{
    (void)ep;
}

/* ---- the chip ----------------------------------------------------------------------------------- */

void gpio_cfg(GPIO_TypeDef *port, unsigned pin, uint32_t mode)
{
    (void)port;
    (void)pin;
    (void)mode;
}

void systick_start(bool interrupt)
{
    (void)interrupt;
}

/*
 * The waits of the firmware pass by without the clock moving: proto_step() owns the clock, and the two callers here
 * are the panel's own init (lcd.c) and the pause between beeps (main.c), neither of which the page is waiting for.
 */
void delay_us(uint32_t us)
{
    (void)us;
}

void delay_ms(uint32_t ms)
{
    (void)ms;
}

void board_reset(bool stay_in_loader)
{
    (void)stay_in_loader;
    log_printf("reset\n");
    for (;;) {
    }
}

/*
 * The settings page of the flash (fw/app/settings.c keeps it at 0x08052F00, below the calibration block). The page
 * is at that very address here too: the prototype's memory is large enough to hold it, so the firmware's own reading
 * and writing of the page run as they do on the plate, and a setting kept with the right hold outlives the screen it
 * was set on -- but not a reload of the page, which starts from the defaults as a plate with an erased page does.
 */
/*
 * The two pages the firmware reads by their address in the chip's flash, as buffers (tools/proto/overrides.h). The
 * factory block stays zero, which is what a plate whose block does not decode has, and lcd.c then takes the window
 * offsets of the narrow panel - the same thing it did when these were addresses in a 134 MB heap.
 */
uint8_t proto_id_block[64];
uint8_t proto_settings_page[256] = { [0 ... 255] = 0xFF };

bool flash_writable(uint32_t addr, uint32_t len)
{
    return addr == PAGE_ADDR && len <= sizeof proto_settings_page;
}

bool flash_erase_page(uint32_t addr)
{
    if (!flash_writable(addr, FLASH_PAGE_SIZE)) {
        return false;
    }
    memset((void *)(uintptr_t)addr, 0xFF, FLASH_PAGE_SIZE);
    return true;
}

bool flash_write(uint32_t addr, const uint8_t *data, uint16_t len)
{
    if (!flash_writable(addr, len)) {
        return false;
    }
    memcpy((void *)(uintptr_t)addr, data, len);
    return true;
}

/* ---- the firmware's own interface ----------------------------------------------------------------
 *
 * Everything the interface is made of is static in fw/app/main.c, so main.c is included here instead of linked, and
 * its main() is renamed: fw_main() runs once for its init and is left through the longjmp in pd_poll() below.
 */

static jmp_buf init_escape;
static bool leaving_init;

void pd_poll(void)
{
    if (leaving_init) {
        leaving_init = false;
        longjmp(init_escape, 1);
    }
}

#define main fw_main
#include "../../fw/app/main.c"
#undef main

/*
 * One pass of the loop of fw_main(): this is the piece of main.c the prototype repeats, and the only one. Left out
 * of it is what has no host and no volume here -- the command channel and the USB work, the rescan of a disk
 * something has written, and the log of the run -- and the order of the rest is the order main.c has.
 */
static void pass(void)
{
    static uint32_t next_report_ms, next_sensor_log_ms;
    uint8_t event = buttons_take();
    enum ui_state state_before = state;
    enum screen_id screen_before = screen_now;
    bool redraw_now = event != 0;

    while (event != 0) {
        press(event);
        event = buttons_take();
    }
    if ((int32_t)(ticks_ms - next_report_ms) >= 0) {
        read_sensors();
        next_report_ms += REPORT_PERIOD_MS;
        redraw_now = true;
        if (state == UI_RUNNING) {
            if (mode == UI_HOLD) {
                chart_manual_set(hold_dc);
            }
            chart_sample(measured_dc(), ticks_ms);
        }
        if ((int32_t)(ticks_ms - next_sensor_log_ms) >= 0) {
            log_sensors();
            next_sensor_log_ms += SENSOR_LOG_MS;
        }
    }
    run_profile();
    drive_heater();
    update_outputs();
    sound_beeps();
    if (redraw_now || state != state_before || screen_now != screen_before) {
        redraw();
    }
}

/* ---- what the page calls ------------------------------------------------------------------------- */

/* The firmware from its reset: its own init, up to the first pass of its loop. */
EMSCRIPTEN_KEEPALIVE void proto_init(void)
{
    static bool done;

    if (done) {
        return;
    }
    done = true;
    leaving_init = true;
    if (setjmp(init_escape) == 0) {
        fw_main();                              /* its init runs; pd_poll() of the first pass comes back here */
    }
}

/*
 * ms milliseconds of the plate: the firmware's clock (its SysTick handler, which is what times the buttons), the
 * model of the plate, and a pass of the main loop for each of them, which redraws the glass when it has changed.
 */
EMSCRIPTEN_KEEPALIVE void proto_step(uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i++) {
        SysTick_Handler();
        model_ms();
        pass();
    }
}

/* A button of the page down or up, which the firmware reads as the plate reads its two pins. */
EMSCRIPTEN_KEEPALIVE void proto_button(uint32_t which, uint32_t down)
{
    if (which < 2u) {
        button[which].down = down != 0;
    }
}

/* One press as if it came over the command channel (SYSTem:KEY, tools/mhp50.py press): an OR of the BUTTON_* of
 * buttons.h. */
EMSCRIPTEN_KEEPALIVE void proto_press(uint32_t events)
{
    buttons_inject((uint8_t)(events & (BUTTON_A_SHORT | BUTTON_A_LONG | BUTTON_B_SHORT | BUTTON_B_LONG)));
}

/* The glass: LCD_WIDTH x LCD_HEIGHT pixels, RGB565, as they went out to the panel. */
EMSCRIPTEN_KEEPALIVE const uint16_t *proto_framebuffer(void)
{
    return fb;
}

/* Raised by every pixel written, so the page blits only a glass that has changed. */
EMSCRIPTEN_KEEPALIVE uint32_t proto_framebuffer_version(void)
{
    return fb_version;
}

/* The log text the page has not taken yet, as one string; empty when there is none. */
EMSCRIPTEN_KEEPALIVE const char *proto_log_take(void)
{
    const char *from = log_text + log_read;

    if (log_len >= LOG_ROOM) {
        log_len = LOG_ROOM - 1u;
    }
    log_text[log_len] = '\0';
    log_read = log_len;
    return from;
}

/* The colour the firmware holds on the RGB LED, 0x00RRGGBB: the profile's M150, and 0 while no profile runs. */
EMSCRIPTEN_KEEPALIVE uint32_t proto_led(void)
{
    return led_rgb;
}

/* The plate of the model, in tenths of a degree: the page warms the drawing of the plate by it. */
EMSCRIPTEN_KEEPALIVE int32_t proto_plate_dc(void)
{
    return (int32_t)(plate_c * 10.0);
}

int main(void)
{
    proto_init();
    return 0;
}
