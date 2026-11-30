/* The USB disk as the firmware sees it: FatFs over the W25Q64 volume of spi.h. */

#ifndef DISK_H
#define DISK_H

#include <stdbool.h>
#include <stdint.h>

#include "profile.h"

#define DISK_MAX_FILES      16u
#define DISK_NAME_LEN       26u             /* characters of a name kept for display */

struct disk_file {
    char name[DISK_NAME_LEN + 1u];          /* the long name, cut at DISK_NAME_LEN: for display only */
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

/*
 * A file uploaded over USB, staged in RAM: the name (1 to PUT_MAX_NAME bytes), then its bytes at their offsets, then
 * its length, at most PUT_MAX_SIZE. Each returns false for anything it cannot take, and the caller stalls the
 * request. All three run in the USB interrupt and only fill RAM; disk_put_work() does the writing.
 */
bool disk_put_begin(const uint8_t *name, unsigned len);
bool disk_put_data(uint32_t offset, const uint8_t *data, unsigned len);
bool disk_put_end(uint32_t len);

/* Throw away an upload staged but not yet written, and say whether there was one: the start of a run calls this,
 * since the file cannot be written until the run is over and the host has long since been told it was taken. */
bool disk_put_drop(void);

/* From the main loop with the heater off: write the staged file, if there is one, and say whether the disk changed.
 * Nothing staged, or a write that failed (logged), returns false. */
bool disk_put_work(void);

/*
 * Rewrite the volume into the layout it comes with from Miniware and nothing else: an empty FAT, an empty root
 * directory with the MHP50_APP label, the MBR and the BPB as they were. Every file on it is gone, the free space is
 * one piece again, and so is whatever a computer left behind. False with the reason logged. From the main loop with
 * the heater off; takes up to about three seconds of erases and page programs.
 */
bool disk_format(void);

#endif
