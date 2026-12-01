/*
 * G-code profile parser and runner, see profile.h.
 *
 * The tokenizer and the K203, K107 and P001 rules are ported from the Ukuetis kiln controller
 * (ukuetis_controller_fw: main/gcode_parser.c, main/gcode_program_parser.cpp,
 * main/gcode_executor.cpp, main/target_temp_profile_logic.c), and so are the tolerance and settle
 * waits of a heating run, from its handle_k203_tick and handle_k107_tick. Numbers are read straight
 * into integers x1000, no floating point.
 */

#include <stddef.h>

#include "profile.h"
#include "log.h"

#define MAX_ARGS        5u
#define MAX_NUMBER      2000000000      /* x1000: a larger value saturates; the range checks refuse it, except
                                           C (2000000 s) and R, which then just stay at the maximum */
#define MAX_TEMP_MILLI  3276700         /* the largest temperature a 0.1 C int16 holds */

/* The waits, with the defaults of Ukuetis (gcode_executor_types.h DEFAULT_TEMPERATURE_TOLERANCE_C,
 * gcode_constants.h MIN_TEMPERATURE_TOLERANCE_C, TEMPERATURE_STABILIZATION_TIME_MS and _K107_MS). */
#define TOL_DEFAULT_DC      20          /* no P150: 2.0 C */
#define TOL_PCT_MIN_DC      10          /* a percent of the target is at least 1.0 C */
#define TOL_MAX_MILLI       400000      /* P150 D: 400.0 C, the highest setpoint any module allows */
#define TOL_PCT_MAX_MILLI   100000      /* P150 P: 100 % */
#define SETTLE_RAMP_MS      5000u       /* no P151 */
#define SETTLE_HOLD_MS      20000u      /* no P152 */
#define SETTLE_MAX_MS       3600000u    /* P151 and P152 take 0 to 3600 s */
#define STEP_LIMIT_MS       300000u     /* a waiting step gets its planned time, this margin and its settle. The
                                         * margin has to cover DOWN_MARGIN_DC of cooling as well as a lagging heater:
                                         * on the bench 62 -> 52 C took 144 s with the fan where the NTC curve leaves
                                         * it (0 %), and the last degrees went at 0.057 C/s. */
#define DOWN_MARGIN_DC      100         /* 10.0 C: a line still waits this far above its target. The plate sheds it
                                         * inside STEP_LIMIT_MS, but not by much at the bottom of the range: the
                                         * plate cools 0.15-0.30 C/s at 100-145 C and 0.057-0.083 C/s at 52-62 C,
                                         * where 10 C take 144 s. That measurement is what sets STEP_LIMIT_MS. */

struct arg {
    char letter;
    int32_t milli;                      /* value x1000 */
};

/* One tokenized line. */
struct cmd {
    char letter;                        /* upper case */
    uint32_t number;
    const char *rest;                   /* text after the command number */
    const char *end;                    /* end of the line */
    struct arg arg[MAX_ARGS];
    uint8_t n_args;
    bool overflow;                      /* more than MAX_ARGS arguments */
    bool malformed;                     /* a numeric token was dropped: glued junk, bare number, lone letter */
    bool split;                         /* a UTF-8 separator cut a number in two */
};

/* True for the steps that carry a target_dc to check against the limits; fan, beep and LED carry none. */
bool profile_has_target(uint8_t kind)
{
    return kind <= PROFILE_WAIT;
}

/* True for the steps that bring the setpoint to their target_dc; the next step starts from there. */
static bool sets_setpoint(uint8_t kind)
{
    return kind <= PROFILE_HOLD;
}

static bool is_alpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool is_space(char c)
{
    return c == ' ' || (c >= '\t' && c <= '\r');
}

static char upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

/* The byte at p[i], or 0 past the end of the line. */
static uint8_t byte_at(const char *p, const char *end, unsigned i)
{
    return (p + i < end) ? (uint8_t)p[i] : 0;
}

/*
 * Length in bytes of the separator starting at p, or 0. Besides the ASCII spaces, every Unicode
 * character drawn as a space separates tokens (people paste G-code from messengers and documents),
 * the zero-width ones and the byte-order mark included. The degree sign shares the lead byte with
 * the no-break space and is not a separator. U+2028 and U+2029 are left out on purpose: they end a
 * line, and the splitter knows only \n and \r.
 */
static unsigned separator_len(const char *p, const char *end)
{
    uint8_t b0 = byte_at(p, end, 0), b1 = byte_at(p, end, 1), b2 = byte_at(p, end, 2);

    if (p >= end)
        return 0;
    if (b0 < 0x80)
        return is_space((char)b0) ? 1 : 0;
    if (b0 == 0xC2 && b1 == 0xA0)                           /* U+00A0 */
        return 2;
    if (b0 == 0xE1 && b1 == 0x9A && b2 == 0x80)             /* U+1680 */
        return 3;
    if (b0 == 0xE2 && b1 == 0x80)                           /* U+2000..U+200B, U+202F */
        return ((b2 >= 0x80 && b2 <= 0x8B) || b2 == 0xAF) ? 3 : 0;
    if (b0 == 0xE2 && b1 == 0x81 && b2 == 0x9F)             /* U+205F */
        return 3;
    if (b0 == 0xE3 && b1 == 0x80 && b2 == 0x80)             /* U+3000 */
        return 3;
    if (b0 == 0xEF && b1 == 0xBB && b2 == 0xBF)             /* U+FEFF */
        return 3;
    return 0;
}

static const char *skip_separators(const char *p, const char *end)
{
    unsigned n;

    while ((n = separator_len(p, end)) != 0)
        p += n;
    return p;
}

/* The end of the token starting at p: the next separator, ';' or the end of the line. */
static const char *token_end(const char *p, const char *end)
{
    while (p < end && separator_len(p, end) == 0 && *p != ';')
        p++;
    return p;
}

/*
 * Read [sign] digits [. digits] at p into x1000. A nonzero value never rounds down to 0, so
 * "R0.0004" cannot turn into the instant-setpoint R0. Returns the end of the number; *has_digit
 * tells whether there was any digit.
 */
static const char *parse_number(const char *p, const char *end, int32_t *milli, bool *has_digit)
{
    bool neg = false, nonzero = false;
    uint32_t whole = 0, frac = 0, scale = 100;

    *has_digit = false;
    if (p < end && (*p == '+' || *p == '-')) {
        neg = (*p == '-');
        p++;
    }
    while (p < end && is_digit(*p)) {
        whole = whole * 10 + (uint32_t)(*p - '0');
        if (whole > MAX_NUMBER / 1000)
            whole = MAX_NUMBER / 1000;
        nonzero |= (*p != '0');
        *has_digit = true;
        p++;
    }
    if (p < end && *p == '.') {
        p++;
        while (p < end && is_digit(*p)) {
            if (scale != 0) {
                frac += scale * (uint32_t)(*p - '0');
                scale /= 10;
            }
            nonzero |= (*p != '0');
            *has_digit = true;
            p++;
        }
    }
    uint32_t v = whole * 1000 + frac;
    if (v == 0 && nonzero)
        v = 1;
    *milli = neg ? -(int32_t)v : (int32_t)v;
    return p;
}

/*
 * Tokenize one line: a command letter and number, then <letter><number> arguments up to ';'.
 * Words without digits are skipped. Returns false for a line that holds no command (blank,
 * comment, prose), which is not an error.
 */
static bool tokenize(const char *p, const char *end, struct cmd *c)
{
    p = skip_separators(p, end);
    if (p >= end || !is_alpha(*p))
        return false;
    c->letter = upper(*p++);
    if (p >= end || !is_digit(*p))
        return false;
    c->number = 0;
    while (p < end && is_digit(*p)) {
        if (c->number < 100000)
            c->number = c->number * 10 + (uint32_t)(*p - '0');
        p++;
    }
    c->rest = p;
    c->end = end;
    c->n_args = 0;
    c->overflow = false;
    c->malformed = false;
    c->split = false;

    while (p < end && *p != ';') {
        p = skip_separators(p, end);
        if (p >= end || *p == ';')
            break;

        if (!is_alpha(*p)) {
            /* A bare number ("R200" with the letter eaten) cannot be told from an argument left
             * out on purpose, so it spoils the line; digit-free junk is harmless. */
            bool digit = false;
            while (p < end && separator_len(p, end) == 0 && *p != ';') {
                digit |= is_digit(*p);
                p++;
            }
            if (digit)
                c->malformed = true;
            continue;
        }

        char letter = upper(*p++);
        int32_t milli;
        bool has_digit;
        const char *num_end = parse_number(p, end, &milli, &has_digit);

        if (!has_digit) {
            /* A multi-letter word is prose; a lone letter is an argument whose value was eaten. */
            p = token_end(num_end, end);
            if (p == num_end)
                c->malformed = true;
            continue;
        }
        p = num_end;

        /* A separator run with a UTF-8 separator in it that ends on the continuation of this same
         * number cut one value in half ("T1<NBSP>000" is not T1 and a stray 000). A plain space
         * does not count: prose has bare numbers after spaces. */
        {
            const char *scan = p;
            bool utf8 = false;
            unsigned n;

            while ((n = separator_len(scan, end)) != 0) {
                utf8 |= (n > 1);
                scan += n;
            }
            if (utf8 && scan < end &&
                (is_digit(*scan) || ((*scan == '.' || *scan == ',') && scan + 1 < end && is_digit(scan[1]))))
                c->split = true;
        }

        /* The number must be followed by a separator, ';' or the end. */
        if (p < end && separator_len(p, end) == 0 && *p != ';') {
            c->malformed = true;
            p = token_end(p, end);
            continue;
        }

        if (c->n_args < MAX_ARGS) {
            c->arg[c->n_args].letter = letter;
            c->arg[c->n_args].milli = milli;
            c->n_args++;
        } else {
            c->overflow = true;
        }
    }
    return true;
}

/* How many arguments carry the letter; *v gets the value of the last one. */
static unsigned arg_get(const struct cmd *c, char letter, int32_t *v)
{
    unsigned n = 0;

    for (unsigned i = 0; i < c->n_args; i++) {
        if (c->arg[i].letter == letter) {
            *v = c->arg[i].milli;
            n++;
        }
    }
    return n;
}

/* True when every argument letter is one of the letters. */
static bool args_only(const struct cmd *c, const char *letters)
{
    for (unsigned i = 0; i < c->n_args; i++) {
        const char *l = letters;

        while (*l != '\0' && *l != c->arg[i].letter)
            l++;
        if (*l == '\0')
            return false;
    }
    return true;
}

/* x1000 to 0.1, rounded to nearest. */
static int16_t milli_to_dc(int32_t milli)
{
    return (int16_t)((milli + 50) / 100);
}

/* H hours plus M minutes plus C seconds (all x1000) in ms. */
static uint64_t hmc_to_ms(int32_t h, int32_t m, int32_t sec)
{
    return (uint64_t)h * 3600u + (uint64_t)m * 60u + (uint64_t)sec;
}

static const char *add_step(struct profile *p, uint8_t kind, uint16_t line, int16_t target_dc, uint32_t arg)
{
    if (p->n_steps >= PROFILE_MAX_STEPS)
        return "too many steps";
    struct profile_step *s = &p->step[p->n_steps++];

    s->kind = kind;
    s->line = line;
    s->target_dc = target_dc;
    s->arg = arg;
    return NULL;
}

/*
 * The step whose target the next step starts from, NULL when that is not known yet: nothing
 * before it, or a wait, after which the start is the measured temperature.
 */
static const struct profile_step *last_temp_step(const struct profile *p)
{
    for (unsigned i = p->n_steps; i > 0; i--) {
        if (sets_setpoint(p->step[i - 1].kind))
            return &p->step[i - 1];
        if (p->step[i - 1].kind == PROFILE_WAIT)
            return NULL;
    }
    return NULL;
}

/* Each convert function returns NULL when the line is good, else the reason to reject the file. */

static const char *convert_k203(const struct cmd *c, struct profile *p, uint16_t line)
{
    int32_t s = 0, r = 0, h = 0, m = 0, sec = 0;
    unsigned ns = arg_get(c, 'S', &s), nr = arg_get(c, 'R', &r), nh = arg_get(c, 'H', &h), nm = arg_get(c, 'M', &m),
             nsec = arg_get(c, 'C', &sec);

    if (!args_only(c, "SRHMC"))
        return "K203 takes only S, R, H, M and C";
    if (c->malformed)
        return "malformed number";
    if (ns > 1 || nr > 1 || nh > 1 || nm > 1 || nsec > 1)
        return "repeated argument";
    if (ns == 0)
        return "K203 needs S";
    if (s <= 0)
        return "target must be above 0";
    if (s > MAX_TEMP_MILLI)
        return "target too high";
    if (h < 0 || m < 0 || sec < 0)
        return "negative duration";
    int16_t target = milli_to_dc(s);

    if (nr) {
        if (r < 0)
            return "negative rate";
        if (r > 0)
            return add_step(p, PROFILE_RAMP_RATE, line, target, (uint32_t)r);
        if (nh || nm || nsec)
            return "R0 with H, M or C";
        return add_step(p, PROFILE_JUMP, line, target, 0);
    }
    if (nh || nm || nsec) {
        uint64_t ms = hmc_to_ms(h, m, sec);

        if (ms == 0)
            return "zero duration";
        if (ms > UINT32_MAX)
            return "duration too long";
        /* Nothing to ramp: the time asked for would be lost in a plain jump. */
        const struct profile_step *prev = last_temp_step(p);

        if (prev != NULL && prev->target_dc == target)
            return "H, M or C without a temperature change";
        return add_step(p, PROFILE_RAMP_TIME, line, target, (uint32_t)ms);
    }
    return "K203 needs R, H, M or C";
}

static const char *convert_k107(const struct cmd *c, struct profile *p, uint16_t line)
{
    int32_t s = 0, h = 0, m = 0, sec = 0, a = 0;
    unsigned ns, nh, nm, nsec, na;

    if (c->malformed)
        return "malformed number";
    if (!args_only(c, "SHMCA"))
        return "K107 takes only S, H, M, C and A";
    ns = arg_get(c, 'S', &s);
    nh = arg_get(c, 'H', &h);
    nm = arg_get(c, 'M', &m);
    nsec = arg_get(c, 'C', &sec);
    na = arg_get(c, 'A', &a);
    if (ns > 1 || nh > 1 || nm > 1 || nsec > 1 || na > 1)
        return "repeated argument";
    if (na && a != 0)
        return "only A0 is supported";
    if (ns == 0)
        return "K107 needs S";
    if (s <= 0)
        return "target must be above 0";
    if (s > MAX_TEMP_MILLI)
        return "target too high";
    if (h < 0 || m < 0 || sec < 0)
        return "negative duration";
    uint64_t ms = hmc_to_ms(h, m, sec);

    if (ms > UINT32_MAX)
        return "duration too long";
    int16_t target = milli_to_dc(s);
    const char *err = add_step(p, PROFILE_JUMP, line, target, 0);

    if (err == NULL && ms > 0)
        err = add_step(p, PROFILE_HOLD, line, target, (uint32_t)ms);
    return err;
}

static const char *convert_k201(const struct cmd *c, struct profile *p, uint16_t line)
{
    int32_t s = 0;

    if (c->malformed)
        return "malformed number";
    if (!args_only(c, "S"))
        return "K201 takes only S";
    if (arg_get(c, 'S', &s) != 1)
        return "K201 needs one S";
    if (s <= 0)
        return "temperature must be above 0";
    if (s > MAX_TEMP_MILLI)
        return "temperature too high";
    return add_step(p, PROFILE_WAIT, line, milli_to_dc(s), 0);
}

static const char *convert_m200(const struct cmd *c, struct profile *p, uint16_t line)
{
    int32_t s = 0;

    if (c->malformed)
        return "malformed number";
    if (!args_only(c, "S"))
        return "M200 takes only S";
    if (arg_get(c, 'S', &s) != 1)
        return "M200 needs one S";
    if (s < 0 || s > 100000 || s % 1000 != 0)
        return "fan speed must be a whole number of percent, 0 to 100";
    return add_step(p, PROFILE_FAN, line, 0, (uint32_t)(s / 1000));
}

static const char *convert_m150(const struct cmd *c, struct profile *p, uint16_t line)
{
    int32_t v[3] = {0, 0, 0};            /* R, G, B */

    if (c->malformed)
        return "malformed number";
    if (!args_only(c, "RGB"))
        return "M150 takes only R, G and B";
    for (unsigned i = 0; i < 3; i++) {
        char letter = "RGB"[i];
        unsigned n = arg_get(c, letter, &v[i]);

        if (n > 1)
            return "repeated argument";
        if (v[i] < 0 || v[i] > 255000 || v[i] % 1000 != 0)
            return "colour must be a whole number from 0 to 255";
    }
    return add_step(p, PROFILE_LED, line, 0,
                    (uint32_t)(v[0] / 1000) << 16 | (uint32_t)(v[1] / 1000) << 8 | (uint32_t)(v[2] / 1000));
}

static const char *convert_k150(const struct cmd *c, struct profile *p, uint16_t line)
{
    if (c->n_args != 0 || c->malformed || c->overflow)
        return "K150 takes no numbers";
    return add_step(p, PROFILE_BEEP, line, 0, 0);
}

static const char *convert_p001(const struct cmd *c, struct profile *p)
{
    const char *start = skip_separators(c->rest, c->end);
    const char *stop = start;

    for (const char *q = start; q < c->end && *q != ';'; q++) {
        if (!is_space(*q))
            stop = q + 1;
    }
    if (stop == start)
        return "P001 needs a name";
    uint32_t n = (uint32_t)(stop - start);

    if (n > PROFILE_NAME_LEN - 1) {
        n = PROFILE_NAME_LEN - 1;
        while (n > 0 && ((uint8_t)start[n] & 0xC0) == 0x80)   /* do not cut a UTF-8 character */
            n--;
    }
    for (uint32_t i = 0; i < n; i++)
        p->name[i] = start[i];
    p->name[n] = '\0';
    return NULL;
}

static const char *convert_p106(const struct cmd *c, struct profile *p)
{
    int32_t s = 0;

    if (c->split)
        return "number cut by a space";
    if (arg_get(c, 'S', &s) != 1)
        return "P106 needs one S";
    if (s <= 0)
        return "limit must be above 0";
    if (s % 1000 != 0)
        return "limit must be a whole number";
    if (s > MAX_TEMP_MILLI)
        return "limit too high";
    p->p106_dc = milli_to_dc(s);
    return NULL;
}

static const char *convert_p150(const struct cmd *c, struct profile *p)
{
    int32_t d = 0, pct = 0;
    unsigned nd = arg_get(c, 'D', &d), np = arg_get(c, 'P', &pct);

    if (c->split)
        return "number cut by a space";
    if (!args_only(c, "DP"))
        return "P150 takes only D or P";
    if (nd > 1 || np > 1)
        return "repeated argument";
    if (nd + np != 1)
        return "P150 needs D or P";
    int32_t v = nd ? d : pct;

    if (v < 0)
        return "tolerance below 0";
    if (np && v > TOL_PCT_MAX_MILLI)
        return "tolerance above 100 %";
    if (nd && v > TOL_MAX_MILLI)
        return "tolerance above 400.0 C";
    p->tol = (uint16_t)milli_to_dc(v);
    p->tol_is_pct = (np != 0);
    return NULL;
}

static const char *convert_p151(const struct cmd *c, struct profile *p)
{
    int32_t sec = 0;

    if (c->split)
        return "number cut by a space";
    if (!args_only(c, "C"))
        return "P151 takes only C";
    if (arg_get(c, 'C', &sec) != 1)
        return "P151 needs one C";
    if (sec < 0 || sec > (int32_t)SETTLE_MAX_MS)
        return "settle outside 0 to 3600 s";
    p->settle_ramp_ms = (uint32_t)sec;              /* x1000 of a second is already ms */
    return NULL;
}

static const char *convert_p152(const struct cmd *c, struct profile *p)
{
    int32_t sec = 0;

    if (c->split)
        return "number cut by a space";
    if (!args_only(c, "C"))
        return "P152 takes only C";
    if (arg_get(c, 'C', &sec) != 1)
        return "P152 needs one C";
    if (sec < 0 || sec > (int32_t)SETTLE_MAX_MS)
        return "settle outside 0 to 3600 s";
    p->settle_hold_ms = (uint32_t)sec;
    return NULL;
}

/* A command the plate does not run (kiln settings, metadata, anything unknown) is skipped, as Ukuetis does. */
static const char *convert(const struct cmd *c, struct profile *p, uint16_t line)
{
    bool k = (c->letter == 'K');
    bool pc = (c->letter == 'P');
    bool numeric = (k && (c->number == 203 || c->number == 107 || c->number == 201)) ||
                   (pc && (c->number == 106 || c->number == 150 || c->number == 151 || c->number == 152)) ||
                   (c->letter == 'M' && (c->number == 200 || c->number == 150));

    if (numeric && c->overflow)
        return "too many arguments";
    if (k && c->number == 203)
        return convert_k203(c, p, line);
    if (k && c->number == 107)
        return convert_k107(c, p, line);
    if (k && c->number == 201)
        return convert_k201(c, p, line);
    if (k && c->number == 150)
        return convert_k150(c, p, line);
    if (c->letter == 'M' && c->number == 200)
        return convert_m200(c, p, line);
    if (c->letter == 'M' && c->number == 150)
        return convert_m150(c, p, line);
    if (pc && c->number == 1)
        return convert_p001(c, p);
    if (pc && c->number == 106)
        return convert_p106(c, p);
    if (pc && c->number == 150)
        return convert_p150(c, p);
    if (pc && c->number == 151)
        return convert_p151(c, p);
    if (pc && c->number == 152)
        return convert_p152(c, p);
    return NULL;
}

static bool reject(struct profile *p, unsigned line, const char *reason)
{
    p->err_line = (uint16_t)line;
    log_printf("profile rejected, line %u: %s\n", line, reason);
    return false;
}

bool profile_parse(const char *text, uint32_t len, struct profile *p)
{
    const char *cur = text, *end = text + len;
    unsigned line = 0;

    if (len > PROFILE_MAX_TEXT)
        return reject(p, 0, "file longer than 4096 bytes");
    p->name[0] = '\0';
    p->p106_dc = 0;
    p->tol = TOL_DEFAULT_DC;
    p->tol_is_pct = 0;
    p->settle_ramp_ms = SETTLE_RAMP_MS;
    p->settle_hold_ms = SETTLE_HOLD_MS;
    p->n_steps = 0;
    p->err_line = 0;

    while (cur < end) {
        const char *eol = cur;
        struct cmd c;

        line++;
        while (eol < end && *eol != '\n' && *eol != '\r')
            eol++;
        if (tokenize(cur, eol, &c)) {
            const char *err = convert(&c, p, (uint16_t)line);

            if (err != NULL)
                return reject(p, line, err);
        }
        if (eol < end) {
            if (*eol == '\r' && eol + 1 < end && eol[1] == '\n')
                eol++;
            eol++;
        }
        cur = eol;
    }
    if (p->n_steps == 0)
        return reject(p, line, "no steps");
    log_printf("profile \"%s\" loaded: %u steps\n", p->name, (unsigned)p->n_steps);
    return true;
}

/* Log helpers: log_printf has no %f, so 0.1 C and ms print as whole.fraction. */

static const char *sign_of(int32_t dc)
{
    return dc < 0 ? "-" : "";
}

static unsigned whole_of(int32_t dc)
{
    return (unsigned)(dc < 0 ? -dc : dc) / 10;
}

static unsigned frac_of(int32_t dc)
{
    return (unsigned)(dc < 0 ? -dc : dc) % 10;
}

#define C_FMT   "%s%u.%u"
#define C_ARG(dc)   sign_of(dc), whole_of(dc), frac_of(dc)
#define S_FMT   "%u.%u"
#define S_ARG(ms)   (unsigned)((ms) / 1000), (unsigned)(((ms) % 1000) / 100)

/* How long the step lasts when it starts at from_dc; profile.h declares it, because the screen plans the chart of a
 * run out of the same numbers (fw/app/chart.c). */
uint64_t profile_step_ms(const struct profile_step *s, int16_t from_dc)
{
    switch (s->kind) {
    case PROFILE_RAMP_RATE: {
        int32_t delta = (int32_t)s->target_dc - from_dc;
        uint64_t milli = (uint64_t)(delta < 0 ? -delta : delta) * 100u;

        return milli * 3600000u / s->arg;
    }
    case PROFILE_RAMP_TIME:
    case PROFILE_HOLD:
        return s->arg;
    default:
        return 0;
    }
}

/* The tolerance of the waits at this target, 0.1 C: a percent of the target, but never under 1.0 C. */
static int32_t tolerance_dc(const struct profile *p, int16_t target_dc)
{
    int32_t tol = p->tol;

    if (p->tol_is_pct) {
        int32_t t = target_dc < 0 ? -(int32_t)target_dc : target_dc;

        tol = t * tol / 1000;                       /* tol is in 0.1 %, t in 0.1 C */
        if (tol < TOL_PCT_MIN_DC)
            tol = TOL_PCT_MIN_DC;
    }
    return tol;
}

static bool in_tolerance(int16_t measured_dc, int16_t target_dc, int32_t tol)
{
    int32_t err = (int32_t)measured_dc - target_dc;

    return (err < 0 ? -err : err) <= tol;
}

/* What a waiting step waits for, after the body of its line in the log; a step that waits for nothing says so. */
static void log_wait(const struct profile_run *run, uint32_t settle_ms, int32_t tol)
{
    if (!run->waits) {
        log_printf(", by time\n");
        return;
    }
    log_printf(", +-" C_FMT " C for " S_FMT " s, limit " S_FMT " s\n", C_ARG(tol), S_ARG(settle_ms),
               S_ARG(run->limit_ms));
}

/* Begin step run->idx, which starts at run->t0_ms from run->from_dc; fan, beep and LED take effect here. */
static void begin_step(struct profile_run *run, int16_t measured_dc)
{
    const struct profile_step *s = &run->prof->step[run->idx];
    uint64_t dur = profile_step_ms(s, run->from_dc);
    int32_t tol = tolerance_dc(run->prof, s->target_dc);
    uint32_t settle_ms = s->kind == PROFILE_HOLD ? run->prof->settle_hold_ms : run->prof->settle_ramp_ms;
    uint64_t limit;

    /* After a K201 wait a rate ramp starts lower than profile_start planned and may last longer. */
    run->dur_ms = dur > UINT32_MAX ? UINT32_MAX : (uint32_t)dur;
    /* Nothing heats the plate down: a line that begins with the plate so far above its target that only
     * cooling could get there walks by time, as every step did before the waits existed, and no limit can
     * stop the profile on it. That distance is the tolerance plus DOWN_MARGIN_DC, because the tolerance
     * alone is the size of the overshoot a ramp leaves at a line boundary (+2.0 C measured against a
     * tolerance of 2.0 C), and a tenth of a degree must not decide it. The first step of the line decides
     * for the whole line: a K107 is a jump and a hold of one line, both with the same target, and the jump
     * leaves the hold a plate that still carries the ramp's overshoot. A line must therefore never put a
     * step that sets no setpoint ahead of one that does: fan, beep and LED carry target_dc 0 and a K201
     * carries its threshold, so such a step would decide for the whole line. None does today: K203 makes
     * one setpoint step, K107 two with the same target, and the rest make a single step on a line of
     * their own. */
    if (run->idx == 0 || run->prof->step[run->idx - 1].line != s->line)
        run->line_waits = run->heating && (int32_t)measured_dc - s->target_dc <= tol + DOWN_MARGIN_DC;
    run->waits = run->line_waits && sets_setpoint(s->kind);
    limit = (uint64_t)run->dur_ms + STEP_LIMIT_MS + settle_ms;
    run->limit_ms = limit > UINT32_MAX ? UINT32_MAX : (uint32_t)limit;
    run->settling = false;
    run->holding = false;
    run->left_ms = 0;
    run->phase = PROFILE_PHASE_MOVE;
    log_printf("step %u/%u line %u: ", (unsigned)run->idx + 1, (unsigned)run->prof->n_steps, (unsigned)s->line);
    switch (s->kind) {
    case PROFILE_RAMP_RATE:
    case PROFILE_RAMP_TIME:
        log_printf("K203 " C_FMT "->" C_FMT " C in " S_FMT " s", C_ARG(run->from_dc), C_ARG(s->target_dc), S_ARG(run->dur_ms));
        log_wait(run, settle_ms, tol);
        break;
    case PROFILE_JUMP:
        log_printf("jump " C_FMT "->" C_FMT " C", C_ARG(run->from_dc), C_ARG(s->target_dc));
        log_wait(run, settle_ms, tol);
        break;
    case PROFILE_HOLD:
        log_printf("K107 hold " C_FMT " C for " S_FMT " s", C_ARG(s->target_dc), S_ARG(run->dur_ms));
        log_wait(run, settle_ms, tol);
        break;
    case PROFILE_WAIT:
        log_printf("wait until <= " C_FMT " C\n", C_ARG(s->target_dc));
        break;
    case PROFILE_FAN:
        run->fan_pct = (uint8_t)s->arg;
        log_printf("fan %u %%\n", (unsigned)s->arg);
        break;
    case PROFILE_BEEP:
        run->beeps++;
        log_printf("beep\n");
        break;
    case PROFILE_LED:
        run->led[0] = (uint8_t)(s->arg >> 16);
        run->led[1] = (uint8_t)(s->arg >> 8);
        run->led[2] = (uint8_t)s->arg;
        log_printf("led %u %u %u\n", (unsigned)run->led[0], (unsigned)run->led[1], (unsigned)run->led[2]);
        break;
    }
}

uint16_t profile_start(struct profile_run *run, const struct profile *p, int16_t min_dc, int16_t max_dc,
                       int16_t start_dc, bool heating, uint32_t now_ms)
{
    int16_t hi = max_dc;
    int16_t from = start_dc;
    uint64_t total_ms = 0;

    if (p->p106_dc != 0 && p->p106_dc < hi)
        hi = p->p106_dc;
    for (unsigned i = 0; i < p->n_steps; i++) {
        const struct profile_step *s = &p->step[i];
        uint64_t dur = profile_step_ms(s, from);

        if (profile_has_target(s->kind) && (s->target_dc > hi || (sets_setpoint(s->kind) && s->target_dc < min_dc))) {
            log_printf("profile refused, line %u: " C_FMT " C outside " C_FMT ".." C_FMT " C\n", (unsigned)s->line,
                       C_ARG(s->target_dc), C_ARG(min_dc), C_ARG(hi));
            return s->line;
        }
        if (dur > UINT32_MAX) {
            log_printf("profile refused, line %u: step lasts too long\n", (unsigned)s->line);
            return s->line;
        }
        total_ms += dur;
        if (profile_has_target(s->kind))
            from = s->target_dc;
    }
    log_printf("profile \"%s\" starts from " C_FMT " C, %u steps, %u s planned%s\n", p->name, C_ARG(start_dc),
               (unsigned)p->n_steps, (unsigned)(total_ms / 1000),
               heating ? ", waits for the temperature" : ", by time only");

    run->prof = p;
    run->idx = 0;
    run->t0_ms = now_ms;
    run->from_dc = start_dc;
    run->line_waits = false;
    run->begun = false;
    run->heating = heating;
    run->waits = false;
    run->limit_ms = 0;
    run->settling = false;
    run->holding = false;
    run->left_ms = 0;
    run->phase = PROFILE_PHASE_MOVE;
    run->fan_pct = 0;
    run->led[0] = run->led[1] = run->led[2] = 0;
    run->beeps = 0;
    return 0;
}

/* How a step ends its tick. */
enum step_result {
    STEP_RUNNING,
    STEP_DONE,
    STEP_TOO_SLOW,
};

/*
 * A step that walks the setpoint (a ramp, a jump) or takes no time at all (fan, beep, LED). It ends
 * when its planned time has passed, and when it waits also once the plate has stayed within the
 * tolerance of the target for the ramp settle: Ukuetis handle_k203_tick. Only a drop below the
 * tolerance starts that settle again, an overshoot above it does not.
 */
static enum step_result tick_move(struct profile_run *run, uint32_t now_ms, int16_t measured_dc, int16_t *setpoint_dc)
{
    const struct profile_step *s = &run->prof->step[run->idx];
    uint32_t elapsed = now_ms - run->t0_ms;
    int32_t tol;

    if (elapsed < run->dur_ms) {
        if (s->kind == PROFILE_RAMP_RATE || s->kind == PROFILE_RAMP_TIME) {
            int64_t delta = (int64_t)s->target_dc - run->from_dc;

            *setpoint_dc = (int16_t)(run->from_dc + delta * elapsed / run->dur_ms);
        } else {
            *setpoint_dc = s->target_dc;
        }
        run->phase = PROFILE_PHASE_MOVE;
        return STEP_RUNNING;
    }
    if (!run->waits) {
        run->t0_ms += run->dur_ms;                  /* the next step starts where this one planned to end */
        return STEP_DONE;
    }
    *setpoint_dc = s->target_dc;
    tol = tolerance_dc(run->prof, s->target_dc);
    if (!run->settling) {
        if (in_tolerance(measured_dc, s->target_dc, tol)) {
            run->settling = true;
            run->settle0_ms = now_ms;
            log_printf("step %u at " C_FMT " C, settling\n", (unsigned)run->idx + 1, C_ARG(measured_dc));
        }
    } else if (measured_dc < s->target_dc - tol) {
        run->settling = false;
        log_printf("step %u fell to " C_FMT " C, settle again\n", (unsigned)run->idx + 1, C_ARG(measured_dc));
    }
    if (run->settling && now_ms - run->settle0_ms >= run->prof->settle_ramp_ms) {
        run->t0_ms = now_ms;
        return STEP_DONE;
    }
    if (elapsed >= run->limit_ms)
        return STEP_TOO_SLOW;
    if (run->settling) {
        run->phase = PROFILE_PHASE_SETTLE;
        run->left_ms = run->prof->settle_ramp_ms - (now_ms - run->settle0_ms);
    } else {
        run->phase = PROFILE_PHASE_REACH;
        run->left_ms = run->limit_ms - elapsed;
    }
    return STEP_RUNNING;
}

/*
 * A hold. When it waits, the plate must stay within the tolerance for the hold settle before its
 * time starts counting, and leaving the tolerance either way before that settle is over starts the
 * settle again; once the time counts it keeps counting: Ukuetis handle_k107_tick. The limit guards
 * that wait only, so a hold that has begun counting always gets its whole time.
 */
static enum step_result tick_hold(struct profile_run *run, uint32_t now_ms, int16_t measured_dc, int16_t *setpoint_dc)
{
    const struct profile_step *s = &run->prof->step[run->idx];
    uint32_t elapsed = now_ms - run->t0_ms;

    *setpoint_dc = s->target_dc;
    if (!run->waits) {
        if (elapsed >= run->dur_ms) {
            run->t0_ms += run->dur_ms;
            return STEP_DONE;
        }
        run->phase = PROFILE_PHASE_HOLD;
        run->left_ms = run->dur_ms - elapsed;
        return STEP_RUNNING;
    }
    if (!run->holding) {
        int32_t tol = tolerance_dc(run->prof, s->target_dc);
        bool inside = in_tolerance(measured_dc, s->target_dc, tol);

        if (!run->settling && inside) {
            run->settling = true;
            run->settle0_ms = now_ms;
            log_printf("step %u at " C_FMT " C, settling\n", (unsigned)run->idx + 1, C_ARG(measured_dc));
        } else if (run->settling && !inside) {
            run->settling = false;
            log_printf("step %u left the tolerance at " C_FMT " C, settle again\n", (unsigned)run->idx + 1,
                       C_ARG(measured_dc));
        }
        if (run->settling && now_ms - run->settle0_ms >= run->prof->settle_hold_ms) {
            run->holding = true;
            run->hold0_ms = now_ms;
            log_printf("step %u holds " C_FMT " C for " S_FMT " s from " C_FMT " C\n", (unsigned)run->idx + 1,
                       C_ARG(s->target_dc), S_ARG(run->dur_ms), C_ARG(measured_dc));
        }
    }
    if (run->holding) {
        uint32_t held = now_ms - run->hold0_ms;

        if (held >= run->dur_ms) {
            run->t0_ms = now_ms;
            return STEP_DONE;
        }
        run->phase = PROFILE_PHASE_HOLD;
        run->left_ms = run->dur_ms - held;
        return STEP_RUNNING;
    }
    if (elapsed >= run->limit_ms)
        return STEP_TOO_SLOW;
    if (run->settling) {
        run->phase = PROFILE_PHASE_SETTLE;
        run->left_ms = run->prof->settle_hold_ms - (now_ms - run->settle0_ms);
    } else {
        run->phase = PROFILE_PHASE_REACH;
        run->left_ms = run->limit_ms - elapsed;
    }
    return STEP_RUNNING;
}

enum profile_state profile_tick(struct profile_run *run, uint32_t now_ms, int16_t measured_dc, int16_t *setpoint_dc)
{
    const struct profile *p = run->prof;

    run->beeps = 0;
    /* A late tick may span several steps; one that ends on time starts the next where it ended, so
     * the delay does not accumulate. Fan, beep and LED steps last no time and are passed in the same tick. */
    while (run->idx < p->n_steps) {
        const struct profile_step *s = &p->step[run->idx];

        if (!run->begun) {
            begin_step(run, measured_dc);
            run->begun = true;
        }
        if (s->kind == PROFILE_WAIT) {
            if (measured_dc > s->target_dc) {       /* cooling at the heater's own pace: no limit */
                *setpoint_dc = PROFILE_SETPOINT_OFF;
                return PROFILE_RUNNING;
            }
            log_printf("wait passed at " C_FMT " C\n", C_ARG(measured_dc));
            run->t0_ms = now_ms;
            run->from_dc = measured_dc;
        } else {
            enum step_result r = s->kind == PROFILE_HOLD ? tick_hold(run, now_ms, measured_dc, setpoint_dc)
                                                         : tick_move(run, now_ms, measured_dc, setpoint_dc);

            if (r == STEP_RUNNING)
                return PROFILE_RUNNING;
            if (r == STEP_TOO_SLOW) {
                log_printf("step %u too slow: " C_FMT " C, target " C_FMT " C, " S_FMT " s\n", (unsigned)run->idx + 1,
                           C_ARG(measured_dc), C_ARG(s->target_dc), S_ARG(now_ms - run->t0_ms));
                run->fan_pct = 0;
                run->led[0] = run->led[1] = run->led[2] = 0;
                run->beeps = 1;
                *setpoint_dc = PROFILE_SETPOINT_OFF;
                return PROFILE_TOO_SLOW;
            }
            if (sets_setpoint(s->kind))
                run->from_dc = s->target_dc;
        }
        run->idx++;
        run->begun = false;
        if (run->idx == p->n_steps) {
            run->fan_pct = 0;
            run->led[0] = run->led[1] = run->led[2] = 0;
            log_printf("profile \"%s\" finished\n", p->name);
        }
    }
    *setpoint_dc = PROFILE_SETPOINT_OFF;
    return PROFILE_FINISHED;
}
