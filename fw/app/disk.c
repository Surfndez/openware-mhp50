/*
 * FatFs (vendor/fatfs/, configured by ffconf.h) reads the stock volume through disk_read() below, while the host
 * writes the same blocks through msc.c. FatFs keeps sectors of the volume in its buffer, so every scan mounts anew.
 * Nothing here calls board_idle(): a scan runs from start to end between two msc_work() calls.
 */

#include "disk.h"
#include "ff.h"
#include "diskio.h"
#include "log.h"
#include "profile.h"
#include "spi.h"

static FATFS fs;
static char text[PROFILE_MAX_TEXT];
static struct profile prof;

/* ---- The disk I/O layer of FatFs: one drive, always ready ---------------------- */

DSTATUS disk_status(BYTE pdrv)
{
    (void)pdrv;
    return 0;
}

DSTATUS disk_initialize(BYTE pdrv)
{
    (void)pdrv;
    return 0;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    (void)pdrv;
    for (; count != 0; count--, sector++, buff += W25Q_BLOCK_SIZE) {
        w25q_read(W25Q_DISK_BASE + sector * W25Q_BLOCK_SIZE, buff, W25Q_BLOCK_SIZE);
    }
    return RES_OK;
}

/* ---- The profiles ---------------------------------------------------------------- */

/* The name ends in ".gcode", in any case. */
static bool is_gcode(const char *name)
{
    static const char suffix[] = ".gcode";
    unsigned n = 0, k = sizeof suffix - 1u;

    while (name[n] != '\0') {
        n++;
    }
    if (n < k) {
        return false;
    }
    for (unsigned i = 0; i < k; i++) {
        char c = name[n - k + i];

        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
        if (c != suffix[i]) {
            return false;
        }
    }
    return true;
}

/* The file's text into text[]; *len gets its length. */
static FRESULT read_text(const char *name, UINT *len)
{
    FIL f;
    FRESULT r = f_open(&f, name, FA_READ);

    if (r == FR_OK) {
        r = f_read(&f, text, sizeof text, len);
        f_close(&f);
    }
    return r;
}

void disk_scan(void)
{
    DIR dir;
    FILINFO info;
    FRESULT r;
    unsigned files = 0;
    UINT len;

    r = f_mount(&fs, "", 1);
    if (r != FR_OK) {
        log_printf("disk: mount error %u\n", r);
        return;
    }
    r = f_opendir(&dir, "/");
    while (r == FR_OK) {
        r = f_readdir(&dir, &info);
        if (r != FR_OK || info.fname[0] == '\0') {
            break;
        }
        if ((info.fattrib & AM_DIR) || !is_gcode(info.fname)) {
            continue;
        }
        files++;
        log_printf("gcode %s, %lu B\n", info.fname, (unsigned long)info.fsize);
        if (info.fsize > PROFILE_MAX_TEXT) {
            log_printf("gcode: over %u B, not read\n", PROFILE_MAX_TEXT);
        } else if ((r = read_text(info.fname, &len)) == FR_OK) {
            profile_parse(text, len, &prof);
        }
    }
    if (r != FR_OK) {
        log_printf("disk: FatFs error %u\n", r);
    } else {
        log_printf("disk: %u gcode files\n", files);
    }
}
