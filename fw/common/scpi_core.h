/*
 * The core of the command channel, shared by the loader and the application: the pipes of bytes, the parsing of lines,
 * commands and blocks, the error queue, the answers, and the commands every image has. Each image gives it its own
 * commands (struct scpi_image). What the channel says, in both images, is fw/app/scpi.h.
 */

#ifndef SCPI_CORE_H
#define SCPI_CORE_H

#include <stdbool.h>
#include <stdint.h>

/* The pipes: the USB serial port in both images, Bluetooth in the application only. */
enum scpi_pipe {
    SCPI_USB,
    SCPI_BLE,
    SCPI_PIPES,
};

#define SCPI_MAX_ARGS       4u

/*
 * Bytes from the host, from the transport's context (the USB interrupt or the loader's main loop, the Bluetooth write
 * callback): all of them when they fit the input, else none. Returns len or 0.
 */
unsigned scpi_rx(enum scpi_pipe p, const uint8_t *data, unsigned len);

/* The bytes the input has room for now, from the transport's context. */
unsigned scpi_rx_room(enum scpi_pipe p);

/* Up to max bytes of what the pipe has to send, moved into out; returns how many. From the transport's context. */
unsigned scpi_tx(enum scpi_pipe p, uint8_t *out, unsigned max);

/* The host went away: the pipe's input, output and error queue are forgotten, and whatever command was under way.
 * From the context scpi_rx() runs in; the input that comes after it belongs to the new host. */
void scpi_reset(enum scpi_pipe p);

/* From the main loop: executes the complete commands that wait and refills the output of a reply sent in pieces. */
void scpi_poll(void);

/* ---- What an image adds ------------------------------------------------------------------------------- */

struct scpi_pipe_state;
struct scpi_entry;

struct scpi_arg {
    const char *at;
    unsigned len;
};

struct scpi_command {
    const struct scpi_entry *entry;
    bool query;
    unsigned n;
    struct scpi_arg arg[SCPI_MAX_ARGS];
};

enum scpi_block {
    SCPI_BLOCK_KEEP,                        /* the bytes go to data() */
    SCPI_BLOCK_DROP,                        /* they go away: the command is refused, its error in the queue */
    SCPI_BLOCK_WAIT,                        /* not now: begin() is asked again on a later pass, the block waiting */
};

/*
 * A command whose second and last argument is a block: begin() once the block's length is in, with the first
 * argument in c; then data() with its bytes as they arrive; then end() once the ';' or the LF after it has come
 * (whole), or when anything else came after it or the pipe was emptied (not whole: nothing is to be done with it).
 */
struct scpi_sink {
    enum scpi_block (*begin)(struct scpi_pipe_state *q, const struct scpi_command *c, uint32_t len);
    void (*data)(struct scpi_pipe_state *q, const uint8_t *data, unsigned n);
    void (*end)(struct scpi_pipe_state *q, bool whole);
};

#define SCPI_FORM_COMMAND   0x01u
#define SCPI_FORM_QUERY     0x02u
#define SCPI_FORM_BOTH      (SCPI_FORM_COMMAND | SCPI_FORM_QUERY)

struct scpi_entry {
    const char *path;                       /* the mnemonics, ':' between them, the short form in capitals */
    void (*run)(struct scpi_pipe_state *q, const struct scpi_command *c);
    const struct scpi_sink *sink;           /* a command with a block; run is then NULL */
    uint8_t forms;                          /* SCPI_FORM_*: without '?', with it, or both */
    uint8_t param;                          /* for run: the setting of SETTings:<NAME> */
};

struct scpi_image {
    uint8_t mode;                           /* MODE_LOADER or MODE_APP */
    unsigned pipes;                         /* the first this many of enum scpi_pipe */
    uint32_t flash_base, flash_end;         /* what FLASh:ERASe and FLASh:WRITe may change */
    const struct scpi_entry *table;         /* its commands besides those of every image */
    unsigned entries;
};

/* In fw/loader/main.c and fw/app/scpi.c. */
extern const struct scpi_image scpi_image;

/* ---- For the commands of an image ---------------------------------------------------------------------- */

enum scpi_pipe scpi_pipe_of(const struct scpi_pipe_state *q);

/* An error into the pipe's queue: one of every image with its text from the table of scpi_core.c (-1xx, -222, -224,
 * -311, -363), or any with its own words. */
void scpi_fail(struct scpi_pipe_state *q, int16_t code);
void scpi_fail_text(struct scpi_pipe_state *q, int16_t code, const char *text);

/* The text of the answer, held whole until it goes out (400 bytes). */
void scpi_out_char(struct scpi_pipe_state *q, char c);
void scpi_out_str(struct scpi_pipe_state *q, const char *s);
void scpi_out_uint(struct scpi_pipe_state *q, uint32_t v);
void scpi_out_hex(struct scpi_pipe_state *q, uint32_t v, unsigned digits);
void scpi_out_dc(struct scpi_pipe_state *q, int32_t dc);          /* tenths as "235.0", "-2.5" */
void scpi_out_quoted(struct scpi_pipe_state *q, const char *s);   /* a '"' inside goes as '\'' */
void scpi_out_bool(struct scpi_pipe_state *q, bool on);

/*
 * After the text, a block of len bytes: its header goes into the text, its body into the output in pieces as the
 * transport takes the bytes before them. fill() puts n bytes of it into at, from the byte numbered from (the count
 * starts at start). When it cannot it puts what it can, zeros the rest and returns false, and the rest of the block
 * goes as zeros: the length is promised by the header already.
 */
typedef bool (*scpi_fill)(struct scpi_pipe_state *q, uint8_t *at, unsigned n, uint32_t from);
void scpi_out_block(struct scpi_pipe_state *q, uint32_t len, scpi_fill fill, uint32_t start);

/* After the text, more text: next() adds a piece each time the one before it is out, and returns false at the end. */
typedef bool (*scpi_next)(struct scpi_pipe_state *q);
void scpi_out_more(struct scpi_pipe_state *q, scpi_next next);

/* From min to max arguments, none of them empty; -108 or -109 otherwise. */
bool scpi_need_args(struct scpi_pipe_state *q, const struct scpi_command *c, unsigned min, unsigned max);
/* The argument is this word, in any case. */
bool scpi_arg_is(const struct scpi_arg *a, const char *word);
/* A string argument into out (size bytes with the NUL): in double quotes, with no quote inside. */
bool scpi_arg_string(struct scpi_pipe_state *q, const struct scpi_arg *a, char *out, unsigned size);
/* A decimal number with an optional sign and fraction, times scale (1 or 10): a whole one for scale 1, one decimal
 * at most for scale 10. -224 when it is not such a number, -222 when its whole part is 100000000 or more. */
bool scpi_arg_number(struct scpi_pipe_state *q, const struct scpi_arg *a, unsigned scale, int32_t *v);
/* A whole decimal number from 0 to 4294967295: an address or a length. -224 when it is not one, -222 when it is
 * larger. */
bool scpi_arg_uint(struct scpi_pipe_state *q, const struct scpi_arg *a, uint32_t *v);
bool scpi_arg_bool(struct scpi_pipe_state *q, const struct scpi_arg *a, bool *b);

#endif
