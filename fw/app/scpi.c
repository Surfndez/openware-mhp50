/*
 * The application's own commands of the channel of scpi.h: what the plate is doing, the starts and the stop, the
 * settings, USB-PD, the disk and the W25Q64. The pipes, the parsing, the error queue and the commands the loader has
 * as well are in fw/common/scpi_core.c.
 */

#include "scpi.h"

#include <stdbool.h>

#include "board.h"
#include "buttons.h"
#include "disk.h"
#include "heater.h"
#include "mhp50.h"
#include "module.h"
#include "pd.h"
#include "settings.h"
#include "spi.h"
#include "ui.h"

#define ARG_NAME_MAX        256u            /* a string argument: at most a whole line */
#define DIR_NAME_MAX        255u            /* FF_LFN_BUF of ffconf.h: the longest name the directory gives */
#define NOT_A_NUMBER        "9.91E37"
#define MIN_C               50              /* MIN_DC of main.c: the lowest manual setpoint */
#define KEY_MS_DEFAULT      100
#define KEY_MS_MIN          30
#define KEY_MS_MAX          10000
#define KEY_MS_LONG         700             /* LONG_MS of buttons.c */
#define SETTINGS_NODE       "SETTings:"

#define RUN_GOING           "A run is going"
#define DISK_MODE_ON        "USB disk mode is on"

_Static_assert(SCPI_PIPES <= DISK_STREAMS, "a stream of disk.c for every pipe");

static struct scpi_pipe_state *put_owner;  /* the pipe whose block fills the one staging of disk.c */

/* The plate's own screens refuse it now: the disk mode for anything on the volume, a run for a start or a write. */
static bool disk_mode_refuses(struct scpi_pipe_state *q)
{
    if (ui_run() == UI_RUN_DISK) {
        scpi_fail_text(q, -200, DISK_MODE_ON);
        return true;
    }
    return false;
}

static bool running(void)
{
    return ui_run() == UI_RUN_HEAT || ui_run() == UI_RUN_PROG;
}

static bool run_refuses(struct scpi_pipe_state *q)
{
    if (running()) {
        scpi_fail_text(q, -200, RUN_GOING);
        return true;
    }
    return false;
}

/* A refusal of a start in the screen's own words. */
static void refused(struct scpi_pipe_state *q, const char *words)
{
    if (words != 0) {
        scpi_fail_text(q, -221, words);
    }
}

/* An error of the volume, with its text: the errors only the application has are not in the table of the core. */
static void disk_fail(struct scpi_pipe_state *q, enum disk_result r)
{
    static const struct {
        int16_t code;
        const char *text;
    } errors[] = {
        [DISK_NO_FILE] = { -256, "File name not found" }, [DISK_BAD_NAME] = { -257, "File name error" },
        [DISK_ERROR] = { -250, "Mass storage error" },
    };

    scpi_fail_text(q, errors[r].code, errors[r].text);
}

/* What the volume said, as an error of the queue; true when it was fine. */
static bool disk_ok(struct scpi_pipe_state *q, enum disk_result r)
{
    if (r != DISK_OK) {
        disk_fail(q, r);
    }
    return r == DISK_OK;
}

/* The event such a press gives goes in at once; ms only makes it short or long. */
static void syst_key(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    int32_t ms = KEY_MS_DEFAULT;
    bool a, held;

    if (!scpi_need_args(q, c, 1, 2)) {
        return;
    }
    a = scpi_arg_is(&c->arg[0], "A");
    if (!a && !scpi_arg_is(&c->arg[0], "B")) {
        scpi_fail(q, -224);
        return;
    }
    if (c->n == 2u && !scpi_arg_number(q, &c->arg[1], 1, &ms)) {
        return;
    }
    if (ms < KEY_MS_MIN || ms > KEY_MS_MAX) {
        scpi_fail(q, -222);
        return;
    }
    held = ms > KEY_MS_LONG;
    buttons_inject(a ? (held ? BUTTON_A_LONG : BUTTON_A_SHORT) : (held ? BUTTON_B_LONG : BUTTON_B_SHORT));
}

/*
 * Fall over on command: an undefined instruction, which the fault handler of fw/app/fault.c turns into a fault
 * record and a reset into the loader. Nothing is answered - the port goes away with the chip - and the host sees
 * it come back as the loader with SYSTem:FAULt? holding the record.
 */
static void syst_crash(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    if (!scpi_need_args(q, c, 0, 0)) {
        return;
    }
    __asm__ volatile("udf #0");
    __builtin_unreachable();
}

/*
 * Hang on command: interrupts off and a loop that never ends, so nothing kicks the watchdog and it resets the chip.
 * Nobody here re-prescales IWDG, so the window is the one the Miniware bootloader leaves - /128 and 3125 counts,
 * 8.9 to 16 seconds over the LSI spread 45 to 25 kHz (docs/mhp50.md 1.7); 11.8 s measured on the bench plate. The
 * loader then stays in itself, the way it does after any hang.
 *
 * The heater is turned off first. A burst is counted down in SysTick (heater_tick_1ms), which the mask stops, so a
 * burst caught running would keep the PWM going for the whole window with every protection asleep - exactly what
 * the fault handler is careful about. That the driver would lose PD4 and stop anyway is a claim from the IronOS
 * thread, not something measured (docs/mhp50.md 7), so it is not what this rests on.
 */
static void syst_hang(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    if (!scpi_need_args(q, c, 0, 0)) {
        return;
    }
    heater_off();
    __disable_irq();
    for (;;) {
    }
}

static const char *module_word(const struct module *m)
{
    static const char *const plates[] = {
        [PLATE_UNKNOWN] = "PLATE", [PLATE_BS50] = "BS50", [PLATE_AL50] = "AL50", [PLATE_BS50_1] = "BS50_1",
        [PLATE_AL50_1] = "AL50_1", [PLATE_CP50] = "CP50",
    };

    if (m->cls == MODULE_PLATE) {
        return m->subtype < sizeof plates / sizeof *plates ? plates[m->subtype] : "PLATE";
    }
    return m->cls == MODULE_NONE ? "NONE" : module_adapter_name(m->cls);
}

static void measure(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    static const char *const runs[] = {
        [UI_RUN_IDLE] = "IDLE", [UI_RUN_HEAT] = "HEAT", [UI_RUN_PROG] = "PROG", [UI_RUN_END] = "END",
        [UI_RUN_DISK] = "DISK",
    };
    static const char *const inputs[] = {
        [UI_INPUT_NONE] = "NONE", [UI_INPUT_DC] = "DC", [UI_INPUT_USB] = "USB", [UI_INPUT_PD] = "PD",
    };
    struct ui_status st;

    if (!scpi_need_args(q, c, 0, 0)) {
        return;
    }
    ui_status(&st);
    scpi_out_str(q, "RUN=");
    scpi_out_str(q, runs[st.run]);
    scpi_out_str(q, ",MODULE=");
    scpi_out_str(q, module_word(&st.module));
    scpi_out_str(q, ",TEMP=");
    if (st.temp_known) {
        scpi_out_dc(q, st.temp_dc);
    } else {
        scpi_out_str(q, NOT_A_NUMBER);
    }
    scpi_out_str(q, ",SETPOINT=");
    if (st.heating) {
        scpi_out_dc(q, st.setpoint_dc);
    } else {
        scpi_out_str(q, NOT_A_NUMBER);
    }
    scpi_out_str(q, ",POWER=");
    scpi_out_uint(q, st.power_w);
    scpi_out_str(q, ",POWER_MAX=");
    scpi_out_uint(q, st.available_w);
    scpi_out_str(q, ",INPUT=");
    scpi_out_str(q, inputs[st.input]);
    scpi_out_str(q, ",VIN=");
    scpi_out_uint(q, st.vin_mv);
    scpi_out_str(q, ",FILE=");
    scpi_out_quoted(q, st.file);
    scpi_out_str(q, ",STEP=");
    scpi_out_uint(q, st.step);
    scpi_out_str(q, ",STEPS=");
    scpi_out_uint(q, st.steps);
    scpi_out_str(q, ",ELAPSED=");
    scpi_out_uint(q, st.elapsed_s);
    scpi_out_str(q, ",TITLE=");
    scpi_out_quoted(q, st.title);
    scpi_out_str(q, ",MSG=");
    scpi_out_quoted(q, st.msg);
    scpi_out_str(q, ",MSG_RIGHT=");
    scpi_out_quoted(q, st.msg_right);
    scpi_out_str(q, ",BLOCK=");
    scpi_out_quoted(q, st.block);
}

static void temperature(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    int32_t v;

    if (c->query) {
        if (scpi_need_args(q, c, 0, 0)) {
            scpi_out_uint(q, (uint32_t)(ui_manual() / 10));
        }
        return;
    }
    if (!scpi_need_args(q, c, 1, 1) || !scpi_arg_number(q, &c->arg[0], 1, &v)) {
        return;
    }
    if (v < MIN_C || v > ui_max_dc() / 10) {
        scpi_fail(q, -222);
        return;
    }
    ui_set_manual((int16_t)(v * 10));
}

static void heat(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    bool on;

    if (c->query) {
        if (scpi_need_args(q, c, 0, 0)) {
            scpi_out_bool(q, running());
        }
        return;
    }
    if (!scpi_need_args(q, c, 1, 1) || !scpi_arg_bool(q, &c->arg[0], &on)) {
        return;
    }
    if (!on) {
        ui_stop();
        return;
    }
    if (ui_run() == UI_RUN_HEAT || disk_mode_refuses(q)) {      /* manual heating already heats at TEMPerature */
        return;
    }
    if (ui_run() == UI_RUN_PROG) {
        scpi_fail_text(q, -200, RUN_GOING);
        return;
    }
    refused(q, ui_heat());
}

static void prog_run(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    char name[ARG_NAME_MAX + 1u];
    unsigned index;

    if (!scpi_need_args(q, c, 1, 1) || !scpi_arg_string(q, &c->arg[0], name, sizeof name) || disk_mode_refuses(q)
        || run_refuses(q) || !disk_ok(q, disk_find(name, &index))) {
        return;
    }
    refused(q, ui_run_program(index));
}

/* What a setting is on the channel against what it is kept in: degrees there, tenths of a degree here. */
static unsigned setting_scale(uint8_t s)
{
    return s == SETTING_TIP_OFFSET_DC || s >= SETTING_PRESET_1 ? 10u : 1u;
}

static void out_setting(struct scpi_pipe_state *q, uint8_t s)
{
    int16_t v = settings_get(s);

    if (s == SETTING_BEEP || s == SETTING_TILT) {
        scpi_out_bool(q, v != 0);
    } else if (s == SETTING_TIP_OFFSET_DC) {
        scpi_out_dc(q, v);
    } else {
        scpi_out_uint(q, (uint32_t)v / setting_scale(s));
    }
}

static void setting(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    uint8_t s = c->entry->param;
    int32_t v;

    if (c->query) {
        if (scpi_need_args(q, c, 0, 0)) {
            out_setting(q, s);
        }
        return;
    }
    if (!scpi_need_args(q, c, 1, 1)) {
        return;
    }
    if (s == SETTING_BEEP || s == SETTING_TILT) {
        bool on;

        if (!scpi_arg_bool(q, &c->arg[0], &on)) {
            return;
        }
        v = on;
    } else if (!scpi_arg_number(q, &c->arg[0], setting_scale(s), &v)) {
        return;
    }
    if (v < settings_min(s) || v > settings_max(s)) {
        scpi_fail(q, -222);
        return;
    }
    if ((v - settings_min(s)) % settings_step(s) != 0) {
        scpi_fail(q, -224);
        return;
    }
    if (!run_refuses(q)) {
        ui_setting(s, (int16_t)v);
    }
}

static void settings_all(struct scpi_pipe_state *q, const struct scpi_command *c);

static void pd_query(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    uint32_t mv = 0, ma = 0, pdo[PD_MAX_PDO];
    unsigned n;

    if (!scpi_need_args(q, c, 0, 0)) {
        return;
    }
    if (!pd_contract(&mv, &ma)) {
        mv = ma = 0;
    }
    n = pd_source_caps(pdo);
    scpi_out_str(q, "CONTRACT_MV=");
    scpi_out_uint(q, mv);
    scpi_out_str(q, ",CONTRACT_MA=");
    scpi_out_uint(q, ma);
    scpi_out_str(q, ",PDO_COUNT=");
    scpi_out_uint(q, n);
    for (unsigned i = 0; i < n; i++) {
        scpi_out_str(q, ",PDO");
        scpi_out_uint(q, i + 1u);
        scpi_out_str(q, "=0x");
        scpi_out_hex(q, pdo[i], 8);
    }
}

/* The next file of the root directory as ,"<name>,,<size>"; false after the last one. */
static bool next_dir_entry(struct scpi_pipe_state *q)
{
    char name[DIR_NAME_MAX + 1u];
    uint32_t bytes;
    enum disk_result r = disk_next_file(scpi_pipe_of(q), name, sizeof name, &bytes);

    if (r != DISK_OK) {
        if (r != DISK_NO_FILE) {
            disk_fail(q, DISK_ERROR);
        }
        return false;
    }
    scpi_out_str(q, ",\"");
    for (const char *s = name; *s != '\0'; s++) {
        scpi_out_char(q, *s == '"' ? '\'' : *s);
    }
    scpi_out_str(q, ",,");
    scpi_out_uint(q, bytes);
    scpi_out_char(q, '"');
    return true;
}

static void mmem_cat(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    uint32_t used, free;

    if (!scpi_need_args(q, c, 0, 0) || disk_mode_refuses(q)
        || !disk_ok(q, disk_open_dir(scpi_pipe_of(q), &used, &free))) {
        return;
    }
    scpi_out_uint(q, used);
    scpi_out_char(q, ',');
    scpi_out_uint(q, free);
    scpi_out_more(q, next_dir_entry);
}

/* The file of the pipe's stream of disk.c; one that cannot be read to the length its block promised says so. */
static bool fill_file(struct scpi_pipe_state *q, uint8_t *at, unsigned n, uint32_t from)
{
    unsigned got = disk_read_file(scpi_pipe_of(q), at, n);

    (void)from;
    if (got == n) {
        return true;
    }
    for (unsigned i = got; i < n; i++) {
        at[i] = 0;
    }
    disk_fail(q, DISK_ERROR);
    return false;
}

static void mmem_data_query(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    char name[ARG_NAME_MAX + 1u];
    uint32_t size;

    if (!scpi_need_args(q, c, 1, 1) || !scpi_arg_string(q, &c->arg[0], name, sizeof name) || disk_mode_refuses(q)
        || !disk_ok(q, disk_open_file(scpi_pipe_of(q), name, &size))) {
        return;
    }
    scpi_out_block(q, size, fill_file, 0);
}

/*
 * MMEMory:DATA "<name>",<block>: the bytes go into the staging of disk.c, if nothing refuses the write; the file is
 * written once the ';' or the LF after the block has come, unless what refuses it came about meanwhile. The staging
 * is one: a pipe whose block finds it taken waits for it.
 */
static enum scpi_block put_begin(struct scpi_pipe_state *q, const struct scpi_command *c, uint32_t len)
{
    char name[DISK_PUT_MAX_NAME + 1u];

    if (put_owner != 0 && put_owner != q) {
        return SCPI_BLOCK_WAIT;
    }
    if (!scpi_arg_string(q, &c->arg[0], name, sizeof name) || disk_mode_refuses(q) || run_refuses(q)) {
        return SCPI_BLOCK_DROP;
    }
    if (len > DISK_PUT_MAX_SIZE) {
        scpi_fail(q, -222);
        return SCPI_BLOCK_DROP;
    }
    if (!disk_put_begin(name)) {
        disk_fail(q, DISK_BAD_NAME);
        return SCPI_BLOCK_DROP;
    }
    put_owner = q;
    return SCPI_BLOCK_KEEP;
}

static void put_data(struct scpi_pipe_state *q, const uint8_t *data, unsigned n)
{
    (void)q;
    disk_put_data(data, n);
}

static void put_end(struct scpi_pipe_state *q, bool whole)
{
    put_owner = 0;
    if (whole && !disk_mode_refuses(q) && !run_refuses(q) && !disk_put_end()) {
        disk_fail(q, DISK_ERROR);
    }
}

static const struct scpi_sink mmem_data = { put_begin, put_data, put_end };

static void mmem_del(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    char name[ARG_NAME_MAX + 1u];

    if (scpi_need_args(q, c, 1, 1) && scpi_arg_string(q, &c->arg[0], name, sizeof name) && !disk_mode_refuses(q)
        && !run_refuses(q)) {
        disk_ok(q, disk_delete(name));
    }
}

static void mmem_init(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    if (scpi_need_args(q, c, 0, 0) && !disk_mode_refuses(q) && !run_refuses(q) && !disk_format()) {
        disk_fail(q, DISK_ERROR);
    }
}

static bool fill_spi(struct scpi_pipe_state *q, uint8_t *at, unsigned n, uint32_t from)
{
    (void)q;
    w25q_read(from, at, (uint16_t)n);
    return true;
}

static void spi_read(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    uint32_t addr, len;

    if (!scpi_need_args(q, c, 2, 2) || !scpi_arg_uint(q, &c->arg[0], &addr) || !scpi_arg_uint(q, &c->arg[1], &len)) {
        return;
    }
    if (addr > W25Q_SIZE || len > W25Q_SIZE - addr) {
        scpi_fail(q, -222);
        return;
    }
    scpi_out_block(q, len, fill_spi, addr);
}

/* The settings go in the order SETTings? answers them in. */
static const struct scpi_entry table[] = {
    { "SYSTem:KEY", syst_key, 0, SCPI_FORM_COMMAND, 0 },
    { "SYSTem:CRASh", syst_crash, 0, SCPI_FORM_COMMAND, 0 },
    { "SYSTem:HANG", syst_hang, 0, SCPI_FORM_COMMAND, 0 },
    { "MEASure", measure, 0, SCPI_FORM_QUERY, 0 },
    { "TEMPerature", temperature, 0, SCPI_FORM_BOTH, 0 },
    { "HEAT", heat, 0, SCPI_FORM_BOTH, 0 },
    { "PROGram:RUN", prog_run, 0, SCPI_FORM_COMMAND, 0 },
    { "SETTings", settings_all, 0, SCPI_FORM_QUERY, 0 },
    { SETTINGS_NODE "BACKLIGHT", setting, 0, SCPI_FORM_BOTH, SETTING_BACKLIGHT },
    { SETTINGS_NODE "BEEP", setting, 0, SCPI_FORM_BOTH, SETTING_BEEP },
    { SETTINGS_NODE "DC_POWER", setting, 0, SCPI_FORM_BOTH, SETTING_DC_POWER_W },
    { SETTINGS_NODE "PD_POWER", setting, 0, SCPI_FORM_BOTH, SETTING_PD_POWER_W },
    { SETTINGS_NODE "TIP_OFFSET", setting, 0, SCPI_FORM_BOTH, SETTING_TIP_OFFSET_DC },
    { SETTINGS_NODE "TILT", setting, 0, SCPI_FORM_BOTH, SETTING_TILT },
    { SETTINGS_NODE "PRESET_1", setting, 0, SCPI_FORM_BOTH, SETTING_PRESET_1 },
    { SETTINGS_NODE "PRESET_2", setting, 0, SCPI_FORM_BOTH, SETTING_PRESET_2 },
    { SETTINGS_NODE "PRESET_3", setting, 0, SCPI_FORM_BOTH, SETTING_PRESET_3 },
    { SETTINGS_NODE "PRESET_4", setting, 0, SCPI_FORM_BOTH, SETTING_PRESET_4 },
    { "PD", pd_query, 0, SCPI_FORM_QUERY, 0 },
    { "MMEMory:CATalog", mmem_cat, 0, SCPI_FORM_QUERY, 0 },
    { "MMEMory:DATA", mmem_data_query, 0, SCPI_FORM_QUERY, 0 },
    { "MMEMory:DATA", 0, &mmem_data, SCPI_FORM_COMMAND, 0 },
    { "MMEMory:DELete", mmem_del, 0, SCPI_FORM_COMMAND, 0 },
    { "MMEMory:INITialize", mmem_init, 0, SCPI_FORM_COMMAND, 0 },
    { "SPI:READ", spi_read, 0, SCPI_FORM_QUERY, 0 },
};

/* Every setting as NAME=value, the names those of their entries in the table. */
static void settings_all(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    bool first = true;

    if (!scpi_need_args(q, c, 0, 0)) {
        return;
    }
    for (unsigned i = 0; i < sizeof table / sizeof *table; i++) {
        if (table[i].run == setting) {
            if (!first) {
                scpi_out_char(q, ',');
            }
            first = false;
            scpi_out_str(q, table[i].path + sizeof SETTINGS_NODE - 1u);
            scpi_out_char(q, '=');
            out_setting(q, table[i].param);
        }
    }
}

/* The application rewrites the loader, nothing else (docs/SPEC.md 1). */
const struct scpi_image scpi_image = {
    .mode = MODE_APP,
    .pipes = SCPI_PIPES,
    .flash_base = LOADER_BASE,
    .flash_end = APP_BASE,
    .table = table,
    .entries = sizeof table / sizeof *table,
};
