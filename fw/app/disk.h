/* The USB disk as the firmware sees it: FatFs over the W25Q64 volume of spi.h. */

#ifndef DISK_H
#define DISK_H

#include <stdbool.h>
#include <stdint.h>

#include "profile.h"

#define DISK_MAX_FILES      16u
#define DISK_NAME_LEN       64u             /* bytes of a name kept: every name the command channel writes, whole */
#define DISK_PUT_MAX_NAME   64u             /* bytes of the name of a file written over the command channel */
#define DISK_PUT_MAX_SIZE   PROFILE_MAX_TEXT    /* bytes of such a file: the longest profile the application reads */
#define DISK_STREAMS        2u              /* reads of the volume carried across passes at once: one a pipe of scpi.h */

struct disk_file {
    char name[DISK_NAME_LEN + 1u];          /* the long name, cut at DISK_NAME_LEN: the glass shows less of it */
    char open_name[13];                     /* the 8.3 name (or the name itself when it is one): opens the file */
    bool valid;                             /* profile_parse() accepts the text */
    uint16_t err_line;                      /* not valid: the line it rejects, 0 when none is to blame */
    char title[PROFILE_NAME_LEN];           /* valid: the P001 name, empty when the file has none */
};

/*
 * Mount the volume anew and list the .gcode files of its root directory, the first DISK_MAX_FILES of them, in
 * directory order, without the macOS "._" companions: the name, the size and what profile_parse() makes of the text
 * go into the log. A volume that does not mount is only logged and leaves an empty list; nothing here writes it.
 */
void disk_scan(void);

/* The files found by the last disk_scan(). */
unsigned disk_count(void);
const struct disk_file *disk_file(unsigned index);

/* Read file index of the list again and parse it into *p; false when it cannot be read or parsed (p->err_line). */
bool disk_load(unsigned index, struct profile *p);

/*
 * Room for the log of a run, in RUNLOG.TXT of the root directory: the file is emptied and given one unbroken block of
 * size bytes, whose first byte's W25Q64 address goes into flash. The clusters are allocated without their contents
 * being written, and they have to be one run of 4 KB blocks, because the run then writes those bytes itself
 * (runlog.c) and the FAT is not touched until it ends. False, with the reason logged, when the volume has no such
 * block; the file is left empty then, not half grown. The heater must be off: this writes the FAT and the directory.
 */
bool disk_runlog_alloc(uint32_t size, uint32_t *flash);

/* Cut RUNLOG.TXT down to size bytes, the length of the run that has just ended, and free the rest of its chain.
 * False with the reason logged. The heater must be off. */
bool disk_runlog_trim(uint32_t size);

/* What the volume did with a request of the command channel (scpi.c). */
enum disk_result {
    DISK_OK,
    DISK_NO_FILE,                           /* no file of that name in the root directory, or no file left in it */
    DISK_BAD_NAME,                          /* not a name of the root directory */
    DISK_ERROR,                             /* the volume did not mount, or FatFs failed (logged) */
};

/*
 * A file written over the command channel, staged in RAM: begin with its name (1 to DISK_PUT_MAX_NAME bytes of
 * printable ASCII, none of what FAT forbids, false otherwise), then its bytes in order, DISK_PUT_MAX_SIZE at most,
 * then the end writes it into the root directory through FatFs, replacing a file of that name: false when that
 * failed (logged). From the main loop, the end with the heater off.
 */
bool disk_put_begin(const char *name);
void disk_put_data(const uint8_t *data, unsigned len);
bool disk_put_end(void);

/* Delete a file of the root directory (not a directory). The heater must be off. */
enum disk_result disk_delete(const char *name);

/*
 * Rewrite the volume into the layout it comes with from Miniware and nothing else: an empty FAT, an empty root
 * directory with the MHP50_APP label, the MBR and the BPB as they were. Every file on it is gone, the free space is
 * one piece again, and so is whatever a computer left behind. False with the reason logged. From the main loop with
 * the heater off; takes up to about three seconds of erases and page programs.
 */
bool disk_format(void);

/* The three writes above, counted since the start, whether they worked or not: the list is read again after each. */
uint32_t disk_writes(void);

/* Which file of the last disk_scan() this name of the root directory is: the list holds programs only, so a file
 * that is there but not a .gcode one of the first DISK_MAX_FILES is DISK_NO_FILE. */
enum disk_result disk_find(const char *name, unsigned *index);

/*
 * Reads of the volume carried across passes of the main loop, a stream for each pipe of the command channel: a file
 * in pieces, or the root directory a file at a time. Whatever else mounts the volume in between (a scan, a write, the
 * room for a run's log) makes FatFs forget what the stream had open; its next call opens that again and goes back to
 * where it stood: the file by its 8.3 name and position, the directory by the entries it has already read.
 */

/* Open a file of the root directory for reading, from its start; its size goes into size. */
enum disk_result disk_open_file(unsigned stream, const char *name, uint32_t *size);

/* The next bytes of the file, up to len of them; fewer when it ended early or FatFs failed (logged). */
unsigned disk_read_file(unsigned stream, uint8_t *dst, unsigned len);

/* Open the root directory for disk_next_file(); the bytes its clusters hold and the bytes still free go into used and
 * free. */
enum disk_result disk_open_dir(unsigned stream, uint32_t *used, uint32_t *free);

/* The next file of the root directory (directories are passed over): its name, cut to size bytes with the NUL, and
 * its length; DISK_NO_FILE after the last one. */
enum disk_result disk_next_file(unsigned stream, char *name, unsigned size, uint32_t *bytes);

#endif
