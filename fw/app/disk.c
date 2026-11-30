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
static struct disk_file files[DISK_MAX_FILES];
static unsigned n_files;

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

/* src into the array dst of size bytes, cut short if it does not fit. */
static void copy_text(char *dst, unsigned size, const char *src)
{
    unsigned i;

    for (i = 0; i + 1u < size && src[i] != '\0'; i++) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

static void keep_file(const FILINFO *info, bool valid, const struct profile *p)
{
    struct disk_file *f = &files[n_files++];

    copy_text(f->name, sizeof f->name, info->fname);
    copy_text(f->open_name, sizeof f->open_name, info->altname[0] != '\0' ? info->altname : info->fname);
    f->valid = valid;
    f->err_line = valid ? 0 : p->err_line;
    copy_text(f->title, sizeof f->title, valid ? p->name : "");
}

void disk_scan(void)
{
    DIR dir;
    FILINFO info;
    FRESULT r;
    unsigned files_seen = 0;
    UINT len;

    n_files = 0;
    r = f_mount(&fs, "", 1);
    if (r != FR_OK) {
        log_printf("disk: mount error %u\n", r);
        return;
    }
    r = f_opendir(&dir, "/");
    while (r == FR_OK) {
        bool valid = false;

        r = f_readdir(&dir, &info);
        if (r != FR_OK || info.fname[0] == '\0') {
            break;
        }
        if ((info.fattrib & AM_DIR) || !is_gcode(info.fname) || (info.fname[0] == '.' && info.fname[1] == '_')) {
            continue;
        }
        files_seen++;
        log_printf("gcode %s, %lu B\n", info.fname, (unsigned long)info.fsize);
        prof.err_line = 0;
        if (info.fsize > PROFILE_MAX_TEXT) {
            log_printf("gcode: over %u B, not read\n", PROFILE_MAX_TEXT);
        } else if ((r = read_text(info.fname, &len)) == FR_OK) {
            valid = profile_parse(text, len, &prof);
        }
        if (n_files < DISK_MAX_FILES) {
            keep_file(&info, valid, &prof);
        }
    }
    if (r != FR_OK) {
        log_printf("disk: FatFs error %u\n", r);
    } else {
        log_printf("disk: %u gcode files\n", files_seen);
    }
}

unsigned disk_count(void)
{
    return n_files;
}

const struct disk_file *disk_file(unsigned index)
{
    return &files[index];
}

bool disk_load(unsigned index, struct profile *p)
{
    UINT len;
    FRESULT r;

    p->err_line = 0;
    if (index >= n_files || f_mount(&fs, "", 1) != FR_OK) {
        return false;
    }
    r = read_text(files[index].open_name, &len);
    if (r != FR_OK) {
        log_printf("disk: cannot read %s, error %u\n", files[index].open_name, r);
        return false;
    }
    return profile_parse(text, len, p);
}
