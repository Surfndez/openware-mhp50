/*
 * FatFs (vendor/fatfs/, configured by ffconf.h) reads the stock volume through disk_read() below, while the host
 * writes the same blocks through msc.c. FatFs keeps sectors of the volume in its buffer, so every scan mounts anew.
 * Nothing here calls board_idle(): a scan runs from start to end between two msc_work() calls.
 *
 * The application writes the volume itself for three things, each of them with the heater off. Two go through FatFs:
 * making room for the log of a run before the run starts (disk_runlog_alloc, cut down again by disk_runlog_trim once
 * the run is over; runlog.c then writes those bytes itself, without FatFs) and storing a file uploaded over USB
 * (disk_put_*). The third, disk_format(), does not: it programs the boot sector, the FAT and the root directory of an
 * empty volume as raw pages, so that emptying the disk needs no more of FatFs than reading it does. Each of the three
 * ends in msc_medium_changed(), which has the host throw away the FAT and the root directory it has cached and read
 * them again; a host that keeps the volume mounted across a run can still put its stale copy back when it unmounts,
 * and the cure for that is a format (docs/SPEC.md 1).
 */

#include "disk.h"
#include "board.h"
#include "ff.h"
#include "diskio.h"
#include "log.h"
#include "mhp50.h"
#include "msc.h"
#include "profile.h"
#include "spi.h"
#include "usb.h"

#define RUNLOG_NAME     "RUNLOG.TXT"        /* not ".gcode": disk_scan() would take it for a profile */

_Static_assert(PUT_MAX_SIZE == PROFILE_MAX_TEXT, "an uploaded file is as long as a profile may be");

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

/* One sector is one erase block of the W25Q64, so one block write per sector; w25q_write_block refuses an address
 * outside the volume, which is the one thing that keeps FatFs away from the rest of the chip. */
DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    (void)pdrv;
    for (; count != 0; count--, sector++, buff += W25Q_BLOCK_SIZE) {
        if (!w25q_write_block(W25Q_DISK_BASE + sector * W25Q_BLOCK_SIZE, buff)) {
            return RES_ERROR;
        }
        msc_medium_changed();               /* whatever the host has cached of this volume is now out of date */
    }
    return RES_OK;
}

/* Every write above is through by the time it returns, so a sync has nothing to do. */
DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    (void)pdrv;
    (void)buff;
    return cmd == CTRL_SYNC ? RES_OK : RES_PARERR;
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

/* ---- Room for the log of a run --------------------------------------------------- */

/* The W25Q64 address of the first byte of cluster n of the mounted volume. */
static uint32_t cluster_addr(uint32_t n)
{
    return W25Q_DISK_BASE + (uint32_t)(fs.database + (n - 2u) * fs.csize) * W25Q_BLOCK_SIZE;
}

/* The FAT12 entry of cluster n, read straight off the flash: 0 free, the next cluster, or an end-of-chain mark. */
static uint32_t fat12_next(uint32_t n)
{
    uint8_t pair[2];
    uint32_t value;

    w25q_read(W25Q_DISK_BASE + (uint32_t)fs.fatbase * W25Q_BLOCK_SIZE + n + n / 2u, pair, sizeof pair);
    value = (uint32_t)pair[0] | ((uint32_t)pair[1] << 8);
    return (n & 1u) != 0 ? value >> 4 : value & 0x0FFFu;
}

/* Open the file for writing, with the volume mounted anew; FR_OK leaves it open. */
static FRESULT open_runlog(FIL *f, BYTE mode)
{
    FRESULT r = f_mount(&fs, "", 1);

    return r == FR_OK ? f_open(f, RUNLOG_NAME, (BYTE)(FA_WRITE | mode)) : r;
}

/* Close the file, keeping the first error: f_close writes the directory entry back, so its own result counts. */
static FRESULT close_file(FIL *f, FRESULT r)
{
    FRESULT closed = f_close(f);

    return r != FR_OK ? r : closed;
}

/* Cut the file down to size bytes and free the rest of its chain. */
static FRESULT cut_runlog(uint32_t size)
{
    FRESULT r;
    FIL f;

    r = open_runlog(&f, FA_OPEN_EXISTING);
    if (r == FR_OK) {
        r = f_lseek(&f, size);
        if (r == FR_OK) {
            r = f_truncate(&f);
        }
        r = close_file(&f, r);
    }
    return r;
}

bool disk_runlog_alloc(uint32_t size, uint32_t *flash)
{
    uint32_t clusters = (size + W25Q_BLOCK_SIZE - 1u) / W25Q_BLOCK_SIZE;
    uint32_t cluster;
    FRESULT r;
    FIL f;

    /* Empty to start with, so the whole chain is allocated afresh from the first free cluster: extending what the
     * last run left would thread the new clusters around whatever the host has written since, and the walk below
     * would refuse the result. */
    r = open_runlog(&f, FA_CREATE_ALWAYS);
    if (r != FR_OK) {
        log_printf("runlog: cannot open %s, error %u\n", RUNLOG_NAME, r);
        return false;
    }
    /* The run writes the file's bytes without FatFs, as 4 KB blocks of flash, which only holds while a cluster is
     * one sector of the volume and the chain below is unbroken; the walk itself reads the FAT as FAT12. */
    if (fs.csize != 1u || fs.fs_type != FS_FAT12) {
        log_printf("runlog: %u sectors a cluster, FAT type %u\n", fs.csize, fs.fs_type);
        f_close(&f);
        return false;
    }
    /* One unbroken block of free clusters, found and written into the FAT without a byte of data: growing the file
     * with f_lseek instead would thread it through whatever gaps the volume has, and the walk below would refuse
     * that. FR_DENIED here means the volume has the room but not in one piece. */
    r = f_expand(&f, size, 1);
    cluster = f.obj.sclust;
    r = close_file(&f, r);
    if (r != FR_OK) {
        log_printf("runlog: no room for %lu B, error %u, %s emptied\n", (unsigned long)size, r, RUNLOG_NAME);
        cut_runlog(0);                      /* what did get allocated is of no use: give it back to the volume */
        return false;
    }
    for (uint32_t i = 1; i < clusters; i++) {
        uint32_t next = fat12_next(cluster + i - 1u);

        if (next != cluster + i) {
            log_printf("runlog: chain breaks after cluster %lu, %s emptied\n",
                       (unsigned long)(cluster + i - 1u), RUNLOG_NAME);
            cut_runlog(0);                  /* the room is of no use to the run: give it back to the volume */
            return false;
        }
    }
    *flash = cluster_addr(cluster);
    log_printf("runlog: %s, %lu B from cluster %lu at 0x%lX\n", RUNLOG_NAME, (unsigned long)size,
               (unsigned long)cluster, (unsigned long)*flash);
    return true;
}

bool disk_runlog_trim(uint32_t size)
{
    FRESULT r = cut_runlog(size);

    if (r != FR_OK) {
        log_printf("runlog: cannot cut %s to %lu B, error %u\n", RUNLOG_NAME, (unsigned long)size, r);
        return false;
    }
    return true;
}

/* ---- A file uploaded over USB ----------------------------------------------------- */

/* The requests come in the USB interrupt, the writing in disk_put_work(); the state says whose the buffer is. */
enum put_state {
    PUT_IDLE,                               /* nothing staged */
    PUT_NAMED,                              /* a name is in, the data may come */
    PUT_READY,                              /* the length is in: disk_put_work() writes the file */
    PUT_WRITING,                            /* disk_put_work() has the buffer */
};

static struct {
    char     name[PUT_MAX_NAME + 1u];
    uint32_t filled;                        /* bytes of data[] this upload has sent: the end of the file at most */
    uint32_t len;
    uint8_t  data[PUT_MAX_SIZE];
} put;
static volatile enum put_state put_state;

/* A name for the root directory of the volume: printable ASCII, no path and none of what FAT forbids. */
static bool name_ok(const uint8_t *name, unsigned len)
{
    static const char forbidden[] = "/\\:*?\"<>|";

    if (len == 0 || len > PUT_MAX_NAME) {
        return false;
    }
    for (unsigned i = 0; i < len; i++) {
        if (name[i] < ' ' || name[i] > '~') {
            return false;
        }
        for (unsigned k = 0; k < sizeof forbidden - 1u; k++) {
            if (name[i] == (uint8_t)forbidden[k]) {
                return false;
            }
        }
    }
    return true;
}

bool disk_put_begin(const uint8_t *name, unsigned len)
{
    if (put_state == PUT_WRITING || !name_ok(name, len)) {
        return false;
    }
    put_state = PUT_IDLE;
    for (unsigned i = 0; i < len; i++) {
        put.name[i] = (char)name[i];
    }
    put.name[len] = '\0';
    put.len = 0;
    put.filled = 0;
    put_state = PUT_NAMED;
    return true;
}

bool disk_put_data(uint32_t offset, const uint8_t *data, unsigned len)
{
    if (put_state != PUT_NAMED || offset > PUT_MAX_SIZE || len > PUT_MAX_SIZE - offset) {
        return false;
    }
    for (unsigned i = 0; i < len; i++) {
        put.data[offset + i] = data[i];
    }
    if (len != 0u && offset + len > put.filled) {   /* an empty chunk fills nothing: it must not raise the mark */
        put.filled = offset + len;
    }
    return true;
}

bool disk_put_end(uint32_t len)
{
    /* No further than this upload has sent: the buffer is not cleared between uploads, so a longer file would end
     * in whatever the one before it left there. */
    if (put_state != PUT_NAMED || len > put.filled) {
        return false;
    }
    put.len = len;
    put_state = PUT_READY;
    return true;
}

bool disk_put_drop(void)
{
    uint32_t lock = usb_lock();
    bool     had = put_state == PUT_NAMED || put_state == PUT_READY;

    /* PUT_WRITING is not ours to touch, and cannot be here: disk_put_work() holds it only inside its own call. */
    if (had) {
        put_state = PUT_IDLE;
    }
    usb_unlock(lock);
    return had;
}

bool disk_put_work(void)
{
    UINT done = 0;
    uint32_t lock;
    FRESULT r;
    FIL f;

    /* Taking the buffer over, with the interrupt held off, as msc_work() takes its own job over: a REQ_PUT_BEGIN
     * in between would otherwise replace the name and the length of the file being written here. */
    lock = usb_lock();
    if (put_state != PUT_READY) {
        usb_unlock(lock);
        return false;
    }
    put_state = PUT_WRITING;
    usb_unlock(lock);
    r = f_mount(&fs, "", 1);
    if (r == FR_OK) {
        r = f_open(&f, put.name, FA_WRITE | FA_CREATE_ALWAYS);
    }
    if (r == FR_OK) {
        r = f_write(&f, put.data, put.len, &done);
        if (r == FR_OK && done != put.len) {
            r = FR_DENIED;
        }
        r = close_file(&f, r);
    }
    put_state = PUT_IDLE;
    if (r != FR_OK) {
        log_printf("put: %s, %lu B, error %u\n", put.name, (unsigned long)put.len, r);
        return false;
    }
    log_printf("put: %s, %lu B written\n", put.name, (unsigned long)put.len);
    return true;
}

/* ---- Formatting the volume --------------------------------------------------------- */

/*
 * The stock volume in the only bytes of its seven leading sectors that are not zero: an MBR with one FAT12 partition
 * of 449 sectors at LBA 63, that partition's BPB, a FAT holding nothing but its two reserved entries, and a root
 * directory holding nothing but the volume label. Everything else of those sectors is zero, which is exactly what an
 * empty FAT and an empty root directory are. The bytes are the plate's own, read off its disk; tools/mhp50.py checks
 * every field of the geometry they describe.
 */
static const uint8_t mbr_partition[] = {
    0x00, 0x01, 0x01, 0x00,                 /* not bootable, first sector in cylinder-head-sector */
    0x01,                                   /* type 01: FAT12 */
    0x00, 0x08, 0x01,                       /* last sector in cylinder-head-sector */
    0x3F, 0x00, 0x00, 0x00,                 /* 63: the first sector */
    0xC1, 0x01, 0x00, 0x00,                 /* 449 sectors */
};
static const uint8_t bpb[] = {
    0xEB, 0xFE, 0x90,                       /* a jump to itself: the volume is not bootable */
    'M', 'S', 'D', 'O', 'S', '5', '.', '0',
    0x00, 0x10,                             /* 4096 bytes a sector */
    0x01,                                   /* one sector a cluster */
    0x01, 0x00,                             /* one reserved sector */
    0x01,                                   /* one FAT */
    0x00, 0x02,                             /* 512 root directory entries */
    0xC1, 0x01,                             /* 449 sectors */
    0xF8,                                   /* a fixed medium */
    0x01, 0x00,                             /* one sector of FAT */
    0x3F, 0x00, 0xFF, 0x00,                 /* sectors a track, heads */
    0x3F, 0x00, 0x00, 0x00,                 /* 63 hidden sectors: where the partition starts */
    0x00, 0x00, 0x00, 0x00,                 /* no 32-bit sector count */
    0x80, 0x00, 0x29,                       /* drive 0x80, extended boot signature */
    0xC1, 0x01, 0x21, 0x50,                 /* volume id */
    'N', 'O', ' ', 'N', 'A', 'M', 'E', ' ', ' ', ' ', ' ',
    'F', 'A', 'T', ' ', ' ', ' ', ' ', ' ',
};
static const uint8_t boot_signature[] = { 0x55, 0xAA };
static const uint8_t empty_fat[] = { 0xF8, 0xFF, 0xFF };    /* the entries of clusters 0 and 1, nothing allocated */
static const uint8_t volume_label[] = { 'M', 'H', 'P', '5', '0', '_', 'A', 'P', 'P', ' ', ' ', 0x08 };

#define VOLUME_LBA          63u             /* the partition, in sectors of the disk */

/* A run of template bytes and where it goes, counted from the start of the disk. */
struct piece {
    uint32_t at;
    const uint8_t *bytes;
    uint8_t len;
};

static const struct piece format_pieces[] = {
    { 446u, mbr_partition, sizeof mbr_partition },
    { 510u, boot_signature, sizeof boot_signature },
    { VOLUME_LBA * W25Q_BLOCK_SIZE, bpb, sizeof bpb },
    { VOLUME_LBA * W25Q_BLOCK_SIZE + 510u, boot_signature, sizeof boot_signature },
    { (VOLUME_LBA + 1u) * W25Q_BLOCK_SIZE, empty_fat, sizeof empty_fat },
    { (VOLUME_LBA + 2u) * W25Q_BLOCK_SIZE, volume_label, sizeof volume_label },
};

/* The MBR, then the BPB, the FAT and the four sectors of the root directory. */
static const uint16_t format_sectors[] = {
    0u, VOLUME_LBA, VOLUME_LBA + 1u, VOLUME_LBA + 2u, VOLUME_LBA + 3u, VOLUME_LBA + 4u, VOLUME_LBA + 5u,
};

static uint8_t page[W25Q_PAGE_SIZE];        /* one page of a sector being formatted */

/* Rewrite one sector of the disk from the template: erased, then programmed page by page out of zeros and whatever
 * template bytes fall inside each page. Zeros, not the 0xFF of erased flash, are what makes a FAT entry free and
 * what ends a directory. */
static bool write_format_sector(uint32_t sector)
{
    uint32_t base = sector * W25Q_BLOCK_SIZE;

    if (!w25q_erase_block(W25Q_DISK_BASE + base)) {
        return false;
    }
    for (uint32_t at = 0; at < W25Q_BLOCK_SIZE; at += W25Q_PAGE_SIZE) {
        for (unsigned i = 0; i < W25Q_PAGE_SIZE; i++) {
            page[i] = 0;
        }
        for (unsigned k = 0; k < sizeof format_pieces / sizeof *format_pieces; k++) {
            const struct piece *piece = &format_pieces[k];

            for (unsigned i = 0; i < piece->len; i++) {
                uint32_t to = piece->at + i;

                if (to >= base + at && to - base - at < W25Q_PAGE_SIZE) {
                    page[to - base - at] = piece->bytes[i];
                }
            }
        }
        if (!w25q_program_page(W25Q_DISK_BASE + base + at, page)) {
            return false;
        }
    }
    return true;
}

bool disk_format(void)
{
    for (unsigned i = 0; i < sizeof format_sectors / sizeof *format_sectors; i++) {
        iwdg_kick();                        /* seven sectors: up to three seconds of erases and page programs */
        if (!write_format_sector(format_sectors[i])) {
            log_printf("format: cannot write sector %u\n", format_sectors[i]);
            return false;
        }
    }
    msc_medium_changed();
    log_printf("format: the volume is empty again, label MHP50_APP\n");
    return true;
}
