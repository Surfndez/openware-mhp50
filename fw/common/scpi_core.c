/*
 * The core of the command channel of fw/app/scpi.h: the bytes of each pipe, the parsing of its lines, the error queue,
 * the answers, and the commands both images have. The loader and the application each build it with their own
 * commands (scpi_image).
 *
 * A pipe has two rings of bytes. The transport fills the input and empties the output, in its own context (the USB
 * interrupt of the application, the loader's main loop); scpi_poll() in the main loop empties the input and fills the
 * output. Each ring has one writer of its head and one of its tail, so neither side waits for the other: the bytes go
 * in before the head moves past them, and out before the tail does.
 *
 * A command is carried out once the ';' or the LF that ends it has come: scpi_poll() takes one command of each pipe a
 * pass, and none while the answer of the last one is still going into the output. So the answers come out in the
 * order of the commands, and the screen a command changed is built at the end of the pass (fw/app/main.c), before the
 * next command can read it. A long answer -- a file, the W25Q64, memory, the log, the directory -- is not held
 * anywhere whole: it goes into the output in pieces as the transport takes the bytes before them. A block coming in is
 * not held whole in the input either: its bytes go on to the command's sink as they arrive, and the command is done in
 * the pass that sees the ';' or the LF after it.
 */

#include "scpi_core.h"

#include "board.h"
#include "flash.h"
#include "mhp50.h"
#include "usb.h"

#define IN_SIZE             512u            /* power of two: the indices run free and wrap with uint16_t */
#define OUT_SIZE            512u
#define LINE_MAX            256u            /* bytes of a line, its blocks aside */
#define TEXT_SIZE           400u            /* the longest answer held whole: MEASure? with all its texts at their
                                               longest is about 380 bytes */
#define ERRORS              8u
#define ERROR_TEXT          48u             /* the longest words of the screen, BAR_LEN of fw/app/main.c */
#define CHIP_UID            0x1FFFF7E8u     /* 96 bits */
#define UINT32_DIGITS       10u

_Static_assert((IN_SIZE & (IN_SIZE - 1u)) == 0 && (OUT_SIZE & (OUT_SIZE - 1u)) == 0, "ring sizes are powers of two");

/* The compiler keeps the bytes of a ring on their side of the index that hands them over. */
#define BARRIER()           __asm volatile ("" : : : "memory")

/* Where the parser stands in the line coming in. */
enum parse {
    P_LINE,                 /* a command goes into line[] */
    P_BLOCK_DIGITS,         /* a '#' came: the digit that counts the length's digits */
    P_BLOCK_LENGTH,         /* the length of the block, digit by digit */
    P_BLOCK_START,          /* the length is in: block_start() decides where the bytes go */
    P_BLOCK,                /* the bytes of the block */
    P_BLOCK_END,            /* the block is over: a ';' or the LF comes next, a CR aside */
};

struct error {
    int16_t code;
    char text[ERROR_TEXT];
};

struct ring {
    volatile uint16_t head;                 /* bytes ever put in: the next one goes to [head % size] */
    volatile uint16_t tail;                 /* bytes ever taken out */
};

struct scpi_pipe_state {
    struct ring in, out;
    uint8_t in_buf[IN_SIZE];
    uint8_t out_buf[OUT_SIZE];

    /* scpi_reset() asks, from the transport's side; the main loop does it (take_input). */
    volatile uint8_t resets, resets_done;
    volatile uint16_t reset_at;             /* in.head when it asked: the bytes before it are the old host's */

    enum parse parse;
    char line[LINE_MAX + 2u];               /* the command coming in, a CR and the NUL */
    unsigned len;
    unsigned line_bytes;                    /* of the whole line so far, its blocks aside */
    bool quoted;                            /* inside a string: a ';' or a '#' there is text */
    bool skip;                              /* an error ended the line: the rest of its commands are not carried
                                               out, only the places of its queries among the answers kept */
    unsigned answers;                       /* places of the line's queries so far: a ';' goes before each but the
                                               first, and the LF after them all */
    bool eol;                               /* the LF that ends the answers goes out after the answer going */
    uint8_t digits;                         /* of the block's length still to come */
    uint32_t block_len, block_left;
    const struct scpi_sink *sink;           /* where the block's bytes go; NULL: away */

    char text[TEXT_SIZE];                   /* the answer's text going into the output, from text_at */
    unsigned text_len, text_at;
    scpi_fill fill;                         /* the body of a block answer: left bytes from the byte numbered from */
    uint32_t left, from;
    scpi_next next;                         /* more text after this; NULL: none */

    bool log_read;                          /* a LOG? has gone since the pipe was emptied: log_at is where it ended */
    uint32_t log_at;

    uint32_t flash_addr;                    /* the block of FLASh:WRITe, written once it is all in */
    unsigned flash_got;
    uint8_t flash_buf[FLASH_PAGE_SIZE];

    struct error err[ERRORS];
    uint8_t err_first, err_count;
};

static struct scpi_pipe_state pipes[SCPI_PIPES];

/* ---- The rings ------------------------------------------------------------------------------------ */

unsigned scpi_rx(enum scpi_pipe p, const uint8_t *data, unsigned len)
{
    struct scpi_pipe_state *q = &pipes[p];
    uint16_t head = q->in.head;

    if (IN_SIZE - (uint16_t)(head - q->in.tail) < len) {
        return 0;
    }
    for (unsigned i = 0; i < len; i++) {
        q->in_buf[(uint16_t)(head + i) % IN_SIZE] = data[i];
    }
    BARRIER();
    q->in.head = (uint16_t)(head + len);
    return len;
}

unsigned scpi_rx_room(enum scpi_pipe p)
{
    return IN_SIZE - (uint16_t)(pipes[p].in.head - pipes[p].in.tail);
}

unsigned scpi_tx(enum scpi_pipe p, uint8_t *out, unsigned max)
{
    struct scpi_pipe_state *q = &pipes[p];
    uint16_t tail = q->out.tail;
    unsigned n = (uint16_t)(q->out.head - tail);

    if (q->resets != q->resets_done) {      /* what is in the output is the old host's */
        return 0;
    }
    if (n > max) {
        n = max;
    }
    BARRIER();
    for (unsigned i = 0; i < n; i++) {
        out[i] = q->out_buf[(uint16_t)(tail + i) % OUT_SIZE];
    }
    BARRIER();
    q->out.tail = (uint16_t)(tail + n);
    return n;
}

void scpi_reset(enum scpi_pipe p)
{
    pipes[p].reset_at = pipes[p].in.head;
    pipes[p].resets++;
}

enum scpi_pipe scpi_pipe_of(const struct scpi_pipe_state *q)
{
    return (enum scpi_pipe)(q - pipes);
}

/* A new line begins: nothing of the last one is left but the LF of its answers, when it had queries. */
static void line_start(struct scpi_pipe_state *q)
{
    q->eol = q->eol || q->answers != 0;
    q->parse = P_LINE;
    q->len = 0;
    q->line_bytes = 0;
    q->quoted = false;
    q->skip = false;
    q->answers = 0;
}

/* The block of a command goes nowhere any more: its command is not done. */
static void drop_sink(struct scpi_pipe_state *q)
{
    if (q->sink != 0) {
        q->sink->end(q, false);
        q->sink = 0;
    }
}

/* The error queue goes, and whatever the pipe was in the middle of. */
static void forget(struct scpi_pipe_state *q)
{
    drop_sink(q);
    q->answers = 0;
    line_start(q);
    q->eol = false;
    q->text_len = q->text_at = 0;
    q->left = 0;
    q->next = 0;
    q->log_read = false;
    q->err_count = 0;
}

/*
 * The head of the input this pass may read up to, after a reset scpi_reset() asked for, if any: the old host's input
 * and output dropped with the interrupt held off. The head is taken under the same lock, so a reset asked later in
 * the pass marks a point at or past everything this pass reads.
 */
static uint16_t take_input(struct scpi_pipe_state *q)
{
    uint32_t lock = usb_lock();
    uint8_t asked = q->resets;
    bool reset = asked != q->resets_done;
    uint16_t head;

    if (reset) {
        q->in.tail = q->reset_at;
        q->out.tail = q->out.head;
        q->resets_done = asked;
    }
    head = q->in.head;
    usb_unlock(lock);
    if (reset) {
        forget(q);
    }
    return head;
}

/* The free bytes of the output that follow its head without a wrap. */
static unsigned out_span(struct scpi_pipe_state *q, uint8_t **at)
{
    unsigned h = q->out.head % OUT_SIZE;
    unsigned room = OUT_SIZE - (uint16_t)(q->out.head - q->out.tail);

    *at = &q->out_buf[h];
    return room < OUT_SIZE - h ? room : OUT_SIZE - h;
}

static void out_commit(struct scpi_pipe_state *q, unsigned n)
{
    BARRIER();
    q->out.head = (uint16_t)(q->out.head + n);
}

/* ---- The error queue -------------------------------------------------------------------------------- */

static const struct {
    int16_t code;
    const char *text;
} error_texts[] = {
    { -100, "Command error" },      { -102, "Syntax error" },       { -108, "Parameter not allowed" },
    { -109, "Missing parameter" },  { -113, "Undefined header" },   { -160, "Block data error" },
    { -222, "Data out of range" },  { -224, "Illegal parameter value" }, { -311, "Memory error" },
    { -363, "Input buffer overrun" },
};

/* An error with its own words; a full queue takes the newest as -350 in place of its last entry. */
void scpi_fail_text(struct scpi_pipe_state *q, int16_t code, const char *text)
{
    struct error *e;
    unsigned i;

    if (q->err_count == ERRORS) {
        e = &q->err[(q->err_first + ERRORS - 1u) % ERRORS];
        code = -350;
        text = "Queue overflow";
    } else {
        e = &q->err[(q->err_first + q->err_count) % ERRORS];
        q->err_count++;
    }
    e->code = code;
    for (i = 0; i + 1u < sizeof e->text && text[i] != '\0'; i++) {
        e->text[i] = text[i];
    }
    e->text[i] = '\0';
}

void scpi_fail(struct scpi_pipe_state *q, int16_t code)
{
    for (unsigned i = 0; i < sizeof error_texts / sizeof *error_texts; i++) {
        if (error_texts[i].code == code) {
            scpi_fail_text(q, code, error_texts[i].text);
            return;
        }
    }
}

/* ---- The text of an answer ---------------------------------------------------------------------------- */

void scpi_out_char(struct scpi_pipe_state *q, char c)
{
    if (q->text_len < TEXT_SIZE) {
        q->text[q->text_len++] = c;
    }
}

void scpi_out_str(struct scpi_pipe_state *q, const char *s)
{
    while (*s != '\0') {
        scpi_out_char(q, *s++);
    }
}

void scpi_out_uint(struct scpi_pipe_state *q, uint32_t v)
{
    char digits[UINT32_DIGITS];
    unsigned n = 0;

    do {
        digits[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0);
    while (n != 0) {
        scpi_out_char(q, digits[--n]);
    }
}

void scpi_out_hex(struct scpi_pipe_state *q, uint32_t v, unsigned digits)
{
    while (digits-- != 0) {
        scpi_out_char(q, "0123456789ABCDEF"[(v >> (4u * digits)) & 0xFu]);
    }
}

void scpi_out_dc(struct scpi_pipe_state *q, int32_t dc)
{
    uint32_t a = dc < 0 ? 0u - (uint32_t)dc : (uint32_t)dc;

    if (dc < 0) {
        scpi_out_char(q, '-');
    }
    scpi_out_uint(q, a / 10u);
    scpi_out_char(q, '.');
    scpi_out_char(q, (char)('0' + a % 10u));
}

void scpi_out_quoted(struct scpi_pipe_state *q, const char *s)
{
    scpi_out_char(q, '"');
    for (; *s != '\0'; s++) {
        scpi_out_char(q, *s == '"' ? '\'' : *s);
    }
    scpi_out_char(q, '"');
}

void scpi_out_bool(struct scpi_pipe_state *q, bool on)
{
    scpi_out_str(q, on ? "ON" : "OFF");
}

/* The header of a block of len bytes: #, the count of the length's digits, the length. */
void scpi_out_block(struct scpi_pipe_state *q, uint32_t len, scpi_fill fill, uint32_t start)
{
    unsigned digits = 1;

    for (uint32_t v = len; v >= 10u; v /= 10u) {
        digits++;
    }
    scpi_out_char(q, '#');
    scpi_out_char(q, (char)('0' + digits));
    scpi_out_uint(q, len);
    q->fill = fill;
    q->left = len;
    q->from = start;
}

void scpi_out_more(struct scpi_pipe_state *q, scpi_next next)
{
    q->next = next;
}

/* Whether the answers of the last command, or the LF after them, are still going into the output. */
static bool replying(const struct scpi_pipe_state *q)
{
    return q->text_at < q->text_len || q->left != 0 || q->next != 0 || q->eol;
}

static bool fill_zeros(struct scpi_pipe_state *q, uint8_t *at, unsigned n, uint32_t from)
{
    (void)q;
    (void)from;
    for (unsigned i = 0; i < n; i++) {
        at[i] = 0;
    }
    return true;
}

/* The body of a block into the output as far as it has room; true once all of it is in. */
static bool fill_body(struct scpi_pipe_state *q)
{
    while (q->left != 0) {
        uint8_t *at;
        unsigned n = out_span(q, &at);

        if (n == 0) {
            return false;
        }
        if (n > q->left) {
            n = q->left;
        }
        if (!q->fill(q, at, n, q->from)) {
            q->fill = fill_zeros;
        }
        out_commit(q, n);
        q->from += n;
        q->left -= n;
    }
    return true;
}

/* The answer into the output, as much of it as there is room for, then the LF of the line when its answers are in. */
static void refill(struct scpi_pipe_state *q)
{
    for (;;) {
        while (q->text_at < q->text_len) {
            uint8_t *at;
            unsigned n = out_span(q, &at);

            if (n == 0) {
                return;
            }
            if (n > q->text_len - q->text_at) {
                n = q->text_len - q->text_at;
            }
            for (unsigned i = 0; i < n; i++) {
                at[i] = (uint8_t)q->text[q->text_at + i];
            }
            out_commit(q, n);
            q->text_at += n;
        }
        q->text_len = q->text_at = 0;
        if (q->left != 0) {
            if (!fill_body(q)) {
                return;
            }
        } else if (q->next != 0) {
            if (!q->next(q)) {
                q->next = 0;
            }
        } else if (q->eol) {
            q->eol = false;
            scpi_out_char(q, '\n');
        } else {
            return;
        }
    }
}

/* ---- Parsing a command --------------------------------------------------------------------------------- */

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool is_blank(char c)
{
    return c == ' ' || c == '\t';
}

/* One mnemonic of the input against one of a path: its short or its long form, in any case. */
static bool node_match(const char *pat, unsigned plen, const char *in, unsigned ilen)
{
    unsigned slen = 0;

    while (slen < plen && !(pat[slen] >= 'a' && pat[slen] <= 'z')) {
        slen++;
    }
    if (ilen != slen && ilen != plen) {
        return false;
    }
    for (unsigned i = 0; i < ilen; i++) {
        if (upper(in[i]) != upper(pat[i])) {
            return false;
        }
    }
    return true;
}

/* The header (without its '?') against a path, mnemonic by mnemonic; the leading ':' is optional. */
static bool path_match(const char *path, const char *h, unsigned hlen)
{
    const char *end = h + hlen;

    if (h < end && *h == ':') {
        h++;
    }
    for (;;) {
        const char *pe = path, *he = h;

        while (*pe != '\0' && *pe != ':') {
            pe++;
        }
        while (he < end && *he != ':') {
            he++;
        }
        if (!node_match(path, (unsigned)(pe - path), h, (unsigned)(he - h))) {
            return false;
        }
        if (*pe == '\0' || he == end) {
            return *pe == '\0' && he == end;
        }
        path = pe + 1;
        h = he + 1;
    }
}

/* The entry whose path the header matches, in its form (query or not); NULL when none does. */
static const struct scpi_entry *find_entry(const char *h, unsigned hlen, bool query);

/* The header a command begins with: its start and its length, up to the first blank; 0 for a blank command. */
static unsigned header(const char *s, const char **h)
{
    while (is_blank(*s)) {
        s++;
    }
    *h = s;
    while (*s != '\0' && !is_blank(*s)) {
        s++;
    }
    return (unsigned)(s - *h);
}

enum parsed {
    PARSED,
    EMPTY,                                  /* nothing but blanks: no command at all */
    BAD,                                    /* the error is in the queue */
};

/*
 * line[] as a header and its arguments: the arguments split at the commas outside strings, each with the blanks
 * around it taken off. A '?' at the end of the header makes it a query, also when the header is not one of the table.
 */
static enum parsed parse_line(struct scpi_pipe_state *q, struct scpi_command *c)
{
    const char *h, *p;
    unsigned hlen = header(q->line, &h);

    c->entry = 0;                           /* field by field: the loader has no memset */
    c->query = false;
    c->n = 0;
    if (hlen == 0) {
        return EMPTY;
    }
    p = h + hlen;
    c->query = h[hlen - 1u] == '?';
    if (c->query) {
        hlen--;
    }
    c->entry = find_entry(h, hlen, c->query);
    if (c->entry == 0) {
        scpi_fail(q, -113);
        return BAD;
    }
    while (is_blank(*p)) {
        p++;
    }
    if (*p == '\0') {
        return PARSED;
    }
    for (;;) {
        const char *a = p;
        bool quoted = false;
        unsigned len;

        while (*p != '\0' && (quoted || *p != ',')) {
            quoted = *p == '"' ? !quoted : quoted;
            p++;
        }
        if (quoted) {
            scpi_fail(q, -102);
            return BAD;
        }
        if (c->n == SCPI_MAX_ARGS) {
            scpi_fail(q, -108);
            return BAD;
        }
        len = (unsigned)(p - a);
        while (len != 0 && is_blank(a[len - 1u])) {
            len--;
        }
        while (len != 0 && is_blank(*a)) {
            a++;
            len--;
        }
        c->arg[c->n++] = (struct scpi_arg){ a, len };
        if (*p == '\0') {
            return PARSED;
        }
        p++;
    }
}

bool scpi_need_args(struct scpi_pipe_state *q, const struct scpi_command *c, unsigned min, unsigned max)
{
    if (c->n > max) {
        scpi_fail(q, -108);
        return false;
    }
    for (unsigned i = 0; i < min; i++) {
        if (i >= c->n || c->arg[i].len == 0) {
            scpi_fail(q, -109);
            return false;
        }
    }
    return true;
}

bool scpi_arg_is(const struct scpi_arg *a, const char *word)
{
    unsigned i;

    for (i = 0; i < a->len && word[i] != '\0'; i++) {
        if (upper(a->at[i]) != upper(word[i])) {
            return false;
        }
    }
    return i == a->len && word[i] == '\0';
}

bool scpi_arg_string(struct scpi_pipe_state *q, const struct scpi_arg *a, char *out, unsigned size)
{
    if (a->len < 2u || a->at[0] != '"' || a->at[a->len - 1u] != '"') {
        scpi_fail(q, -224);
        return false;
    }
    if (a->len - 2u >= size) {
        scpi_fail(q, -257);
        return false;
    }
    for (unsigned i = 1; i + 1u < a->len; i++) {
        if (a->at[i] == '"') {
            scpi_fail(q, -102);
            return false;
        }
        out[i - 1u] = a->at[i];
    }
    out[a->len - 2u] = '\0';
    return true;
}

bool scpi_arg_number(struct scpi_pipe_state *q, const struct scpi_arg *a, unsigned scale, int32_t *v)
{
    uint32_t whole = 0;
    unsigned i = 0, tenth = 0;
    bool neg = false, digits = false, finer = false, big = false;

    if (i < a->len && (a->at[i] == '+' || a->at[i] == '-')) {
        neg = a->at[i++] == '-';
    }
    for (; i < a->len && is_digit(a->at[i]); i++) {
        digits = true;
        big = big || whole > 9999999u;      /* so that whole * 10 + tenth still fits */
        whole = big ? whole : whole * 10u + (uint32_t)(a->at[i] - '0');
    }
    if (i < a->len && a->at[i] == '.') {
        for (unsigned k = 0; ++i < a->len && is_digit(a->at[i]); k++) {
            digits = true;
            if (k == 0) {
                tenth = (unsigned)(a->at[i] - '0');
            } else {
                finer = finer || a->at[i] != '0';
            }
        }
    }
    if (!digits || i != a->len || finer || (scale == 1u && tenth != 0)) {
        scpi_fail(q, -224);
        return false;
    }
    if (big) {
        scpi_fail(q, -222);
        return false;
    }
    *v = (int32_t)(scale == 1u ? whole : whole * 10u + tenth);
    *v = neg ? -*v : *v;
    return true;
}

bool scpi_arg_uint(struct scpi_pipe_state *q, const struct scpi_arg *a, uint32_t *v)
{
    uint32_t n = 0;
    bool big = false;

    if (a->len == 0) {
        scpi_fail(q, -224);
        return false;
    }
    for (unsigned i = 0; i < a->len; i++) {
        uint32_t d = (uint32_t)(a->at[i] - '0');

        if (!is_digit(a->at[i])) {
            scpi_fail(q, -224);
            return false;
        }
        big = big || n > (0xFFFFFFFFu - d) / 10u;
        n = n * 10u + d;
    }
    if (big) {
        scpi_fail(q, -222);
        return false;
    }
    *v = n;
    return true;
}

bool scpi_arg_bool(struct scpi_pipe_state *q, const struct scpi_arg *a, bool *b)
{
    if (scpi_arg_is(a, "ON") || scpi_arg_is(a, "1")) {
        *b = true;
    } else if (scpi_arg_is(a, "OFF") || scpi_arg_is(a, "0")) {
        *b = false;
    } else {
        scpi_fail(q, -224);
        return false;
    }
    return true;
}

/* ---- The commands of every image -------------------------------------------------------------------------- */

static void idn(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    const volatile uint8_t *uid = (const volatile uint8_t *)CHIP_UID;

    if (!scpi_need_args(q, c, 0, 0)) {
        return;
    }
    scpi_out_str(q, scpi_image.mode == MODE_LOADER ? "OpenWare,MHP50-LOADER," : "OpenWare,MHP50,");
    for (unsigned i = 0; i < 12u; i++) {
        scpi_out_hex(q, uid[i], 2);
    }
    scpi_out_char(q, ',');
    scpi_out_hex(q, (uint32_t)vectors[VECTOR_ID_WORD], 8);
}

static void syst_err(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    int16_t code = 0;
    const char *text = "No error";

    if (!scpi_need_args(q, c, 0, 0)) {
        return;
    }
    if (q->err_count != 0) {
        code = q->err[q->err_first].code;
        text = q->err[q->err_first].text;
        q->err_first = (uint8_t)((q->err_first + 1u) % ERRORS);
        q->err_count--;
    }
    if (code < 0) {
        scpi_out_char(q, '-');
    }
    scpi_out_uint(q, (uint32_t)(code < 0 ? -code : code));
    scpi_out_char(q, ',');
    scpi_out_quoted(q, text);
}

/*
 * The cause of the last reset, from the flags the loader found (noinit.reset_flags), PINRSTF at bit 26 up to LPWRRSTF
 * at bit 31: the highest one set, since every reset pulls the reset pin as well and sets PINRSTF beside its own flag.
 */
static const char *reset_cause(void)
{
    static const char *const words[] = { "PIN", "POWER", "SOFTWARE", "WATCHDOG", "WINDOW_WATCHDOG", "LOW_POWER" };

    _Static_assert(RCC_PINRSTF == 1u << 26 && RCC_LPWRRSTF == 1u << 31, "the reset flags of RCC_RSTSCKR");
    for (unsigned bit = 31; bit >= 26; bit--) {
        if ((noinit.reset_flags & (1u << bit)) != 0) {
            return words[bit - 26];
        }
    }
    return "UNKNOWN";
}

static void syst_info(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    if (!scpi_need_args(q, c, 0, 0)) {
        return;
    }
    scpi_out_str(q, scpi_image.mode == MODE_LOADER ? "MODE=LOADER,IMAGE_ID=" : "MODE=APP,IMAGE_ID=");
    scpi_out_hex(q, (uint32_t)vectors[VECTOR_ID_WORD], 8);
    scpi_out_str(q, ",RESET=");
    scpi_out_str(q, reset_cause());
}

/* At once: what the output still holds is lost with the reset. */
static void syst_reset(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    if (!scpi_need_args(q, c, 0, 1)) {
        return;
    }
    if (c->n == 1u && !scpi_arg_is(&c->arg[0], "LOAD")) {
        scpi_fail(q, -224);
        return;
    }
    board_reset(c->n == 1u);
}

static void syst_fault(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    static const char *const names[] = { "SP", "R0", "R1", "R2", "R3", "R12", "LR", "PC", "XPSR" };
    volatile struct fault_record *f = &noinit.fault;
    uint32_t regs[] = { f->sp, f->r0, f->r1, f->r2, f->r3, f->r12, f->lr, f->pc, f->xpsr };

    if (!scpi_need_args(q, c, 0, 0) || f->magic != FAULT_MAGIC) {
        return;
    }
    scpi_out_str(q, "IMAGE_ID=");
    scpi_out_hex(q, f->image_id, 8);
    scpi_out_str(q, ",IPSR=");
    scpi_out_uint(q, f->ipsr);
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
        scpi_out_char(q, ',');
        scpi_out_str(q, names[i]);
        scpi_out_char(q, '=');
        scpi_out_hex(q, regs[i], 8);
    }
}

static void syst_fault_clear(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    if (scpi_need_args(q, c, 0, 0)) {
        noinit.fault.magic = 0;
    }
}

/* A byte the ring has written over since the header went goes as a zero. */
static bool fill_log(struct scpi_pipe_state *q, uint8_t *at, unsigned n, uint32_t from)
{
    (void)q;
    for (unsigned i = 0; i < n; i++) {
        uint32_t byte = from + i;

        at[i] = noinit.log.head - byte <= LOG_SIZE ? (uint8_t)noinit.log.buf[byte % LOG_SIZE] : 0;
    }
    return true;
}

/* Bytes written to the log ring since it was emptied; none while no application has set it up since power-on. */
static uint32_t log_head(void)
{
    return noinit.log.magic == LOG_MAGIC ? noinit.log.head : 0;
}

/* What the ring holds that this pipe has not read yet, in whole lines: from where the last LOG? ended, or from the
 * oldest whole line when that is gone or there was none, up to the last LF. */
static void log_query(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    uint32_t head = log_head(), end = head;
    uint32_t from = head > LOG_SIZE ? head - LOG_SIZE : 0;

    if (!scpi_need_args(q, c, 0, 0)) {
        return;
    }
    if (q->log_read && head - q->log_at <= LOG_SIZE) {
        from = q->log_at;
    } else if (from != 0) {
        while (from != head && noinit.log.buf[from % LOG_SIZE] != '\n') {
            from++;
        }
        from = from != head ? from + 1u : head;
    }
    while (end != from && noinit.log.buf[(end - 1u) % LOG_SIZE] != '\n') {
        end--;
    }
    q->log_read = true;
    q->log_at = end;
    scpi_out_block(q, end - from, fill_log, from);
}

static void log_all(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    uint32_t head = log_head();

    if (scpi_need_args(q, c, 0, 0)) {
        scpi_out_block(q, head > LOG_SIZE ? LOG_SIZE : head, fill_log, head > LOG_SIZE ? head - LOG_SIZE : 0);
    }
}

/* Byte by byte: the source may be flash, option bytes or any other mapped memory. */
static bool fill_memory(struct scpi_pipe_state *q, uint8_t *at, unsigned n, uint32_t from)
{
    const volatile uint8_t *src = (const volatile uint8_t *)from;

    (void)q;
    for (unsigned i = 0; i < n; i++) {
        at[i] = src[i];
    }
    return true;
}

static void mem_read(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    uint32_t addr, len;

    if (!scpi_need_args(q, c, 2, 2) || !scpi_arg_uint(q, &c->arg[0], &addr) || !scpi_arg_uint(q, &c->arg[1], &len)) {
        return;
    }
    if (len > 0xFFFFFFFFu - addr) {
        scpi_fail(q, -222);
        return;
    }
    scpi_out_block(q, len, fill_memory, addr);
}

/* [addr, addr + len) inside what this image may change; -222 otherwise. */
static bool flash_inside(struct scpi_pipe_state *q, uint32_t addr, uint32_t len)
{
    if (addr < scpi_image.flash_base || addr >= scpi_image.flash_end || len > scpi_image.flash_end - addr) {
        scpi_fail(q, -222);
        return false;
    }
    return true;
}

static void flas_erase(struct scpi_pipe_state *q, const struct scpi_command *c)
{
    uint32_t addr;

    if (!scpi_need_args(q, c, 1, 1) || !scpi_arg_uint(q, &c->arg[0], &addr)
        || !flash_inside(q, addr, FLASH_PAGE_SIZE)) {
        return;
    }
    if ((addr & (FLASH_PAGE_SIZE - 1u)) != 0) {
        scpi_fail(q, -224);
    } else if (!flash_erase_page(addr)) {
        scpi_fail(q, -311);
    }
}

/* 2 to 256 bytes, an even number of them at an even address. */
static enum scpi_block flas_write_begin(struct scpi_pipe_state *q, const struct scpi_command *c, uint32_t len)
{
    uint32_t addr;

    if (!scpi_arg_uint(q, &c->arg[0], &addr) || !flash_inside(q, addr, len)) {
        return SCPI_BLOCK_DROP;
    }
    if (len > FLASH_PAGE_SIZE) {
        scpi_fail(q, -222);
        return SCPI_BLOCK_DROP;
    }
    if (len == 0 || (len & 1u) != 0 || (addr & 1u) != 0) {
        scpi_fail(q, -224);
        return SCPI_BLOCK_DROP;
    }
    q->flash_addr = addr;
    q->flash_got = 0;
    return SCPI_BLOCK_KEEP;
}

static void flas_write_data(struct scpi_pipe_state *q, const uint8_t *data, unsigned n)
{
    for (unsigned i = 0; i < n && q->flash_got < FLASH_PAGE_SIZE; i++) {
        q->flash_buf[q->flash_got++] = data[i];
    }
}

/* Programmed, read back and compared. */
static void flas_write_end(struct scpi_pipe_state *q, bool whole)
{
    if (whole && !flash_write(q->flash_addr, q->flash_buf, (uint16_t)q->flash_got)) {
        scpi_fail(q, -311);
    }
}

static const struct scpi_sink flas_write = { flas_write_begin, flas_write_data, flas_write_end };

static const struct scpi_entry common[] = {
    { "*IDN", idn, 0, SCPI_FORM_QUERY, 0 },
    { "SYSTem:ERRor", syst_err, 0, SCPI_FORM_QUERY, 0 },
    { "SYSTem:INFO", syst_info, 0, SCPI_FORM_QUERY, 0 },
    { "SYSTem:RESet", syst_reset, 0, SCPI_FORM_COMMAND, 0 },
    { "SYSTem:FAULt", syst_fault, 0, SCPI_FORM_QUERY, 0 },
    { "SYSTem:FAULt:CLEar", syst_fault_clear, 0, SCPI_FORM_COMMAND, 0 },
    { "LOG", log_query, 0, SCPI_FORM_QUERY, 0 },
    { "LOG:ALL", log_all, 0, SCPI_FORM_QUERY, 0 },
    { "MEMory:READ", mem_read, 0, SCPI_FORM_QUERY, 0 },
    { "FLASh:ERASe", flas_erase, 0, SCPI_FORM_COMMAND, 0 },
    { "FLASh:WRITe", 0, &flas_write, SCPI_FORM_COMMAND, 0 },
};

static const struct scpi_entry *find_in(const struct scpi_entry *t, unsigned n, const char *h, unsigned hlen,
                                        bool query)
{
    for (unsigned i = 0; i < n; i++) {
        if ((t[i].forms & (query ? SCPI_FORM_QUERY : SCPI_FORM_COMMAND)) != 0 && path_match(t[i].path, h, hlen)) {
            return &t[i];
        }
    }
    return 0;
}

static const struct scpi_entry *find_entry(const char *h, unsigned hlen, bool query)
{
    const struct scpi_entry *e = find_in(common, sizeof common / sizeof *common, h, hlen, query);

    return e != 0 ? e : find_in(scpi_image.table, scpi_image.entries, h, hlen, query);
}

/* ---- Lines and blocks --------------------------------------------------------------------------------- */

/* The place of a query among the answers of its line: a ';' before it unless it is the first. */
static void place(struct scpi_pipe_state *q)
{
    if (q->answers++ != 0) {
        scpi_out_char(q, ';');
    }
}

static void execute(struct scpi_pipe_state *q)
{
    struct scpi_command c;
    enum parsed parsed = parse_line(q, &c);

    if (parsed != EMPTY && c.query) {
        place(q);
    }
    if (parsed != PARSED) {
        return;
    }
    /* A command that takes a block came without one: its arguments are checked as far as they go, then -160. */
    if (c.entry->sink != 0) {
        if (scpi_need_args(q, &c, 2, 2)) {
            scpi_fail(q, -160);
        }
        return;
    }
    c.entry->run(q, &c);
}

/* A command of a line an error ended: not carried out, but a query keeps its place among the answers. */
static void place_only(struct scpi_pipe_state *q)
{
    const char *h;
    unsigned hlen = header(q->line, &h);

    if (hlen != 0 && h[hlen - 1u] == '?') {
        place(q);
    }
}

/* The line goes on in error from here: the rest of its commands are only places. */
static void line_error(struct scpi_pipe_state *q, int16_t code)
{
    if (!q->skip) {
        scpi_fail(q, code);
        q->skip = true;
    }
}

/* The ';' or the LF after a command has come: it is carried out, and after the LF the line is over. */
static bool command_end(struct scpi_pipe_state *q, bool eol)
{
    if (eol && q->len != 0 && q->line[q->len - 1u] == '\r') {
        q->len--;
    }
    q->line[q->len] = '\0';
    if (q->skip) {
        place_only(q);
    } else {
        execute(q);
    }
    q->len = 0;
    q->quoted = false;
    if (eol) {
        line_start(q);
    }
    return true;
}

/*
 * The length of a block is in: where its bytes go. A command of the tables with a sink, with the block as its second
 * argument, gives them its sink, if it takes them; anything else is an error and the bytes go away. False while the
 * sink cannot start yet: the block waits in the input.
 */
static bool block_start(struct scpi_pipe_state *q)
{
    struct scpi_command c;
    enum parsed parsed;

    q->sink = 0;
    q->block_left = q->block_len;
    q->parse = P_BLOCK;
    if (q->skip) {
        place_only(q);
        return true;
    }
    parsed = parse_line(q, &c);
    if (parsed == EMPTY) {
        line_error(q, -102);
        return true;
    }
    if (c.query) {
        place(q);
    }
    if (parsed == BAD) {
        q->skip = true;
    } else if (c.entry->sink == 0 || c.n > 2u) {
        line_error(q, -108);
    } else if (c.n != 2u || c.arg[0].len == 0) {
        line_error(q, c.n == 1u && c.arg[0].len != 0 ? -102 : -109);
    } else if (c.arg[1].len != 0) {
        line_error(q, -102);                /* the block is glued to something before it */
    } else {
        switch (c.entry->sink->begin(q, &c, q->block_len)) {
        case SCPI_BLOCK_WAIT:
            q->parse = P_BLOCK_START;       /* a command, so nothing was placed: the next try starts clean */
            return false;
        case SCPI_BLOCK_KEEP:
            q->sink = c.entry->sink;
            break;
        case SCPI_BLOCK_DROP:
            break;
        }
    }
    return true;
}

/* The bytes of the block that are in the input, up to its end, to the sink or away. */
static void take_block(struct scpi_pipe_state *q, uint16_t head)
{
    while (q->block_left != 0 && q->in.tail != head) {
        unsigned t = q->in.tail % IN_SIZE;
        unsigned n = (uint16_t)(head - q->in.tail);

        if (n > IN_SIZE - t) {
            n = IN_SIZE - t;
        }
        if (n > q->block_left) {
            n = q->block_left;
        }
        if (q->sink != 0) {
            q->sink->data(q, &q->in_buf[t], n);
        }
        BARRIER();
        q->in.tail = (uint16_t)(q->in.tail + n);
        q->block_left -= n;
    }
}

/* The command of a block has ended with its ';' or LF: the sink does it. */
static void block_end(struct scpi_pipe_state *q)
{
    if (q->sink != 0) {
        const struct scpi_sink *sink = q->sink;

        q->sink = 0;
        sink->end(q, true);
    }
    q->len = 0;
    q->quoted = false;
    q->parse = P_LINE;
}

static bool take_byte(struct scpi_pipe_state *q, uint8_t c);

/* The header of a block is not one: the error, and the rest of the line, this byte with it, goes on in error. */
static bool block_error(struct scpi_pipe_state *q, uint8_t c)
{
    q->parse = P_LINE;
    line_error(q, -160);
    return take_byte(q, c);
}

/* One byte of the input; true when it ended a command, which was carried out. */
static bool take_byte(struct scpi_pipe_state *q, uint8_t c)
{
    switch (q->parse) {
    case P_LINE:
        if (c == '\n') {
            return command_end(q, true);
        }
        if (q->line_bytes > LINE_MAX || (q->line_bytes == LINE_MAX && c != '\r')) {
            line_error(q, -363);
        }
        q->line_bytes++;
        if (c == ';' && !q->quoted) {
            return command_end(q, false);
        }
        if (c == '#' && !q->quoted) {
            q->line[q->len] = '\0';
            q->parse = P_BLOCK_DIGITS;
            return false;
        }
        q->quoted = c == '"' ? !q->quoted : q->quoted;
        if (q->len <= LINE_MAX) {           /* past it only a line in error: its header is kept */
            q->line[q->len++] = (char)c;
        }
        return false;
    case P_BLOCK_DIGITS:
        if (c < '1' || c > '9') {
            return block_error(q, c);
        }
        q->digits = (uint8_t)(c - '0');
        q->block_len = 0;
        q->parse = P_BLOCK_LENGTH;
        return false;
    case P_BLOCK_LENGTH:
        if (!is_digit((char)c)) {
            return block_error(q, c);
        }
        q->block_len = q->block_len * 10u + (uint32_t)(c - '0');
        if (--q->digits == 0) {
            q->parse = P_BLOCK_START;
        }
        return false;
    case P_BLOCK_END:
        if (c == '\r') {
            return false;
        }
        if (c == ';' || c == '\n') {
            block_end(q);
            if (c == '\n') {
                line_start(q);
            }
            return true;
        }
        drop_sink(q);                       /* something glued after the block: the command is not done */
        q->len = 0;
        q->quoted = false;
        q->parse = P_LINE;
        line_error(q, -102);
        return take_byte(q, c);
    default:
        return false;
    }
}

/* One pass of a pipe: its answer into the output, then, when that is all in, one command out of its input. */
static void service(struct scpi_pipe_state *q)
{
    uint16_t head = take_input(q);

    refill(q);
    if (replying(q)) {
        return;
    }
    for (;;) {
        uint8_t c;

        if (q->parse == P_BLOCK_START && !block_start(q)) {
            return;
        }
        if (q->parse == P_BLOCK) {
            take_block(q, head);
            if (q->block_left != 0) {
                return;
            }
            q->parse = P_BLOCK_END;
        }
        if (q->in.tail == head) {
            return;
        }
        c = q->in_buf[q->in.tail % IN_SIZE];
        BARRIER();
        q->in.tail = (uint16_t)(q->in.tail + 1u);
        if (take_byte(q, c)) {
            refill(q);
            return;
        }
    }
}

void scpi_poll(void)
{
    for (unsigned p = 0; p < scpi_image.pipes; p++) {
        service(&pipes[p]);
    }
}
