/* The USB disk as the firmware sees it: FatFs, read-only, over the W25Q64 volume of spi.h. */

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

#endif
