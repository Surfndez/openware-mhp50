/* The USB disk as the firmware sees it: FatFs, read-only, over the W25Q64 volume of spi.h. */

#ifndef DISK_H
#define DISK_H

/*
 * Mount the volume anew and log every .gcode file of its root directory: the name, the size and what profile_parse()
 * makes of the text. A volume that does not mount is only logged; nothing here writes it.
 */
void disk_scan(void);

#endif
