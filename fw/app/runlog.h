/*
 * The log of the run on the plate's own USB disk, in RUNLOG.TXT: the same text that goes into the RAM ring of log.h,
 * written as the run goes, so a computer plugged in afterwards sees what happened without reading the plate's RAM.
 *
 * A heating run writes about 177 B/s (the screen lines on change, the regulator a line a period, the sensors every
 * 10 s), which fills the 1 KB ring in under six seconds: the text has to reach flash while the run lasts. FatFs is
 * used twice and never while anything heats: disk_runlog_alloc() makes room for the file before the run and
 * disk_runlog_trim() cuts it to the bytes written after it. In between this follows the ring and programs the bytes
 * into the file's own flash, a 256-byte page at a time, erasing each 4 KB sector as the file enters it. The FAT and
 * the directory are not touched for the whole run. The file holds 49 minutes of a run; a longer one keeps its start
 * and its last 20 to 25 seconds, with a line in between saying the middle is missing (runlog.c).
 */

#ifndef RUNLOG_H
#define RUNLOG_H

#include <stdint.h>

/* Start the log of a run: make room for the file and take the ring from log_from, which the caller read out of
 * noinit.log.head before the start, so that the lines of the start itself are in the file. A file that cannot be made
 * is logged and leaves the run without one; nothing may heat yet. */
void runlog_begin(uint32_t log_from);

/* From the main loop while the run lasts: the log bytes written since the last call into the file's flash. At most
 * one page program (0.4 to 3 ms) per 256 bytes, plus a sector erase (45 ms typical, up to 400 ms) every 4 KB. This
 * is the only part of the writing that happens while the plate heats, so it is the only one that can hold up the
 * protection checks; it times itself and the closing line below says how long the worst one took. */
void runlog_poll(void);

/* The end of the run, with the heater already off: the tail of the page buffer into flash, the file cut to where the
 * writing stood, and one line into the log with the bytes, the erases and the milliseconds the three steps cost. */
void runlog_end(void);

#endif
