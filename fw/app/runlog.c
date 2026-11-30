/*
 * The file is written once from its start to the end of its body, and the last 4 KB sector of it is a tail that goes
 * round: when the body fills, the line below goes into the file, and from then on only that one sector is written,
 * filled and erased and written from its start again. So a run longer than the body keeps its beginning and the last
 * 20 to 25 seconds, the ones with the reason it stopped, and loses the middle; a run that stops right after the tail
 * has come round keeps only the lines of the stop itself. The file is cut at the end to where the writing stood,
 * which inside the tail is short of the whole file.
 */

#include "runlog.h"

#include <stdbool.h>

#include "board.h"
#include "disk.h"
#include "log.h"
#include "mhp50.h"
#include "spi.h"

#define RUNLOG_SIZE     (512u * 1024u)      /* the whole file: the body below and the 4 KB tail after it */
#define RUNLOG_BODY     (RUNLOG_SIZE - W25Q_BLOCK_SIZE)     /* written once: 49 minutes of a run at 177 B/s */

/* What the file says where its middle is missing, at the start of every pass over the tail sector. It opens with a
 * newline of its own, so it never sits in the middle of the line the writing stood in. */
static const char cut_mark[] = "\n--- log cut, the file is full, the tail follows ---\n";

static struct {
    bool     file;                          /* a file was made for this run */
    bool     writing;                       /* and every page of it so far has gone in */
    uint32_t base;                          /* W25Q64 address of its first byte, a multiple of 4 KB */
    uint32_t written;                       /* the file's length: where in it the next byte goes */
    uint32_t taken;                         /* log bytes taken from the ring, counted as noinit.log.head counts */
    uint32_t lost;                          /* ring bytes overwritten before they were taken */
    uint32_t erases;                        /* 4 KB sectors erased */
    uint32_t open_ms;                       /* making room for the file took this long */
    uint32_t worst_ms;                      /* the longest runlog_poll() of the run */
    uint32_t trim_ms;                       /* the tail of the text and the cut at the end took this long */
    uint16_t fill;                          /* bytes of page[] waiting for a program */
    uint8_t  page[W25Q_PAGE_SIZE];
} rl;

/*
 * page[] into the file at the byte after the last one written. A page is programmed whole, the part past the run's
 * text left at 0xFF, which programs nothing: the file is cut to the bytes written when the run ends, so those bytes
 * are past its end. Erasing comes first whenever the file enters a new 4 KB sector, which the aligned base and the
 * whole pages before this one make the same as an aligned address here; the tail sector coming round again is that
 * same case, with the write position carried back to where the tail starts.
 */
static bool flush(void)
{
    uint32_t at;

    if (rl.fill == 0) {
        return true;
    }
    if (rl.written == RUNLOG_SIZE) {
        rl.written = RUNLOG_BODY;           /* the tail has come round: it is written from its start again */
    }
    at = rl.base + rl.written;
    if (at % W25Q_BLOCK_SIZE == 0) {
        if (!w25q_erase_block(at)) {
            log_printf("runlog: cannot erase 0x%lX\n", (unsigned long)at);
            rl.writing = false;
            return false;
        }
        rl.erases++;
    }
    for (unsigned i = rl.fill; i < W25Q_PAGE_SIZE; i++) {
        rl.page[i] = 0xFF;
    }
    if (!w25q_program_page(at, rl.page)) {
        log_printf("runlog: cannot write 0x%lX\n", (unsigned long)at);
        rl.writing = false;
        return false;
    }
    rl.written += rl.fill;
    rl.fill = 0;
    return true;
}

/* One byte into the file, programmed once a page of them has gathered. */
static bool put_byte(uint8_t c)
{
    rl.page[rl.fill++] = c;
    return rl.fill < W25Q_PAGE_SIZE || flush();
}

/* The next byte starts the tail sector: either the body has just filled or the tail has come round. The write
 * position is a multiple of the page size until the run ends, so it lands on these two exactly. */
static bool at_tail_start(void)
{
    uint32_t pos = rl.written + rl.fill;

    return pos == RUNLOG_BODY || pos == RUNLOG_SIZE;
}

/* The ring bytes up to head into the file, a page at a time, the mark put in wherever the tail starts over.
 * Nothing logs from an interrupt, so no byte appears while this runs; the ring still holds everything from
 * rl.taken on as long as the main loop comes round within the 5.8 s a heating run takes to fill it. */
static void take(uint32_t head)
{
    if (head - rl.taken > LOG_SIZE) {
        rl.lost += head - rl.taken - LOG_SIZE;
        rl.taken = head - LOG_SIZE;
    }
    while (rl.taken != head) {
        if (at_tail_start()) {
            for (const char *s = cut_mark; *s != '\0'; s++) {
                if (!put_byte((uint8_t)*s)) {
                    return;
                }
            }
        }
        if (!put_byte((uint8_t)noinit.log.buf[rl.taken++ & (LOG_SIZE - 1u)])) {
            return;
        }
    }
}

void runlog_begin(uint32_t log_from)
{
    uint32_t at = board_ms();

    rl.file = false;
    rl.writing = false;
    rl.written = 0;
    rl.fill = 0;
    rl.lost = 0;
    rl.erases = 0;
    rl.open_ms = 0;
    rl.worst_ms = 0;
    rl.trim_ms = 0;
    rl.taken = log_from;
    if (!disk_runlog_alloc(RUNLOG_SIZE, &rl.base)) {
        return;                             /* disk.c logged why; the run goes on without a file */
    }
    rl.file = true;
    rl.writing = true;
    rl.open_ms = board_ms() - at;
}

void runlog_poll(void)
{
    uint32_t at, took;

    if (!rl.writing) {
        return;
    }
    at = board_ms();
    take(noinit.log.head);
    took = board_ms() - at;
    if (took > rl.worst_ms) {
        rl.worst_ms = took;
    }
}

void runlog_end(void)
{
    uint32_t at;

    if (!rl.file) {
        return;
    }
    at = board_ms();
    if (rl.writing) {
        take(noinit.log.head);              /* the lines of the stop itself */
        flush();
    }
    rl.writing = false;
    rl.file = false;
    /* Even a run whose writing broke half way is cut to the bytes that did land, so the file is this run and no
     * tail of the one before it. The length is where the writing stood, inside the tail sector when it got that far. */
    disk_runlog_trim(rl.written);           /* its own line in the log says why, if it could not */
    rl.trim_ms = board_ms() - at;
    log_printf("runlog: %lu B written, %lu erases, %lu lost; open %lu ms, worst poll %lu ms, cut %lu ms\n",
               (unsigned long)rl.written, (unsigned long)rl.erases, (unsigned long)rl.lost,
               (unsigned long)rl.open_ms, (unsigned long)rl.worst_ms, (unsigned long)rl.trim_ms);
}
