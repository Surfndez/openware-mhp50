/*
 * Memory map and the vendor USB protocol shared by the loader, the application and the host tool.
 *
 * Keep in sync with: fw/common/image.ld, fw/loader/link.ld, fw/app/link.ld, tools/mhp50.py.
 */

#ifndef MHP50_H
#define MHP50_H

#include <stddef.h>
#include <stdint.h>

/* ---- Flash map ----------------------------------------------------------- */

#define APP_BASE            0x08012000u
#define APP_END             0x08053000u     /* the application and every write end below the calibration block */
#define FLASH_PAGE_SIZE     0x100u

/*
 * Words 7 and 8 of the vector table are reserved by the core: both images carry IMAGE_MAGIC and their
 * build id there.
 */
#define VECTOR_MAGIC_WORD   7u
#define VECTOR_ID_WORD      8u
#define IMAGE_MAGIC         0x4D485035u     /* "MHP5" */
#define APP_MAGIC_ADDR      (APP_BASE + 4u * VECTOR_MAGIC_WORD)

/* The vector table of the running image, in startup.c. */
extern const uintptr_t vectors[];

/* ---- RAM map (both images) ------------------------------------------------ */

/*
 * The Miniware bootloader's own data and stack end at 0x20004B98 (re/boot/rwinit.py); its SysTick handler
 * keeps writing 0x20000070-0x20000078 until an image stops SysTick. The stack of an image grows down from
 * NOINIT_BASE, which also satisfies the bootloader's check (SP & 0x2FFF0000) == 0x20000000.
 */
#define RAM_BASE            0x20000000u
#define NOINIT_BASE         0x2000F800u
#define NOINIT_SIZE         0x800u

/*
 * Exception state saved by the application's fault handler. The registers are the hardware frame
 * stacked at the fault; sp is the stack pointer before it. Valid when magic == FAULT_MAGIC.
 */
struct fault_record {
    uint32_t magic;                         /* FAULT_MAGIC, 0 = none */
    uint32_t image_id;                      /* build id of the image that faulted */
    uint32_t ipsr;                          /* exception number: 2 NMI, 3 HardFault, 16+ IRQ n-16 */
    uint32_t sp;
    uint32_t r0, r1, r2, r3, r12, lr, pc, xpsr;
};

/* Ring buffer of the application's log text; head counts every byte ever written. */
#define LOG_SIZE            1024u           /* power of two */

struct log_ring {
    uint32_t magic;                         /* LOG_MAGIC once the ring is initialised */
    uint32_t head;                          /* total bytes written, wraps at 2^32; next byte goes to buf[head % LOG_SIZE] */
    char     buf[LOG_SIZE];
};

/* Survives every reset except power-on: neither the startup code nor the Miniware bootloader touches it. */
struct noinit {
    uint32_t            boot_magic;         /* BOOT_MAGIC: the next start stays in the loader */
    struct fault_record fault;
    struct log_ring     log;
};

#define BOOT_MAGIC          0x4C4F4144u     /* "LOAD" */
#define FAULT_MAGIC         0x464C5421u     /* "FLT!" */
#define LOG_MAGIC           0x4C4F4731u     /* "LOG1" */

/* Offsets inside struct noinit, mirrored in tools/mhp50.py. */
#define NOINIT_FAULT_OFFSET 0x04u
#define NOINIT_LOG_OFFSET   0x34u           /* magic, head at +4, buf at +8 */

_Static_assert(sizeof(struct noinit) <= NOINIT_SIZE, "struct noinit does not fit");
_Static_assert(offsetof(struct noinit, fault) == NOINIT_FAULT_OFFSET, "fault offset");
_Static_assert(offsetof(struct noinit, log) == NOINIT_LOG_OFFSET, "log offset");
_Static_assert(offsetof(struct log_ring, buf) == 8u, "log buf offset");
_Static_assert(sizeof(struct fault_record) == 48u, "fault record size");
_Static_assert((LOG_SIZE & (LOG_SIZE - 1u)) == 0u, "LOG_SIZE must be a power of two");

extern volatile struct noinit noinit;

/* ---- Vendor protocol ------------------------------------------------------ */

#define USB_VID             0x1209
#define USB_PID             0x0003          /* pid.codes test range; 0x0001 and 0x0002 are the TS1C boards */

#define PROTOCOL_VERSION    1
#define MODE_LOADER         1
#define MODE_APP            2

/* Reply to REQ_INFO, 16 bytes. */
struct info {
    char     magic[4];                      /* "MH50" */
    uint8_t  mode;                          /* MODE_LOADER or MODE_APP */
    uint8_t  protocol;                      /* PROTOCOL_VERSION */
    uint8_t  reserved[2];
    uint32_t app_base;                      /* APP_BASE */
    uint32_t image_id;                      /* build id of the running image */
};

/*
 * Vendor requests on EP0, device recipient. The address of READ, SPI_READ, ERASE and WRITE is
 * (wIndex << 16) | wValue; data is at most 64 bytes. Every error is a STALL.
 */
#define REQ_INFO            0x00u   /* IN  0xC0, 16 bytes: struct info */
#define REQ_READ            0x01u   /* IN  0xC0, any address, wLength <= 64 */
#define REQ_ERASE           0x02u   /* OUT 0x40, no data, loader only: one 256-byte page, aligned, inside [APP_BASE, APP_END) */
#define REQ_WRITE           0x03u   /* OUT 0x40, loader only: 2..64 bytes, an even number, at an even address inside [APP_BASE, APP_END); read back and compared */
#define REQ_CLEAR_FAULT     0x04u   /* OUT 0x40, no data: forget the recorded fault */
#define REQ_RESET           0x06u   /* OUT 0x40, no data, wValue RESET_NORMAL or RESET_LOADER */
#define REQ_SPI_READ        0x09u   /* IN  0xC0, application only: wLength bytes of the W25Q64 from a 24-bit address, command 0x03 over SPI1 */
#define REQ_BUTTON          0x0Au   /* OUT 0x40, no data, application only: wValue = an OR of the BUTTON_* events of fw/app/buttons.h, taken as a press */

/*
 * Uploading a file onto the plate's USB disk, application only: BEGIN with its name, DATA until it is all in the
 * plate's RAM, END with its length, which writes it through FatFs and has the application read the disk again.
 * BEGIN and END are refused while a run is going or while the plate is in its disk mode, so that nothing writes
 * the volume's FAT and directory while the plate heats or while the host owns the volume; DATA only fills the
 * plate's RAM, and without a BEGIN of its own it is refused too. BEGIN drops an upload left unfinished.
 */
#define REQ_PUT_BEGIN       0x0Bu   /* OUT 0x40, 1..PUT_MAX_NAME bytes: the name of the file in the root directory */
#define REQ_PUT_DATA        0x0Cu   /* OUT 0x40, up to 64 bytes at the file offset (wIndex << 16) | wValue */
#define REQ_PUT_END         0x0Du   /* OUT 0x40, no data: the file is (wIndex << 16) | wValue bytes long */

/*
 * Rewrite the plate's USB disk into the empty stock volume, losing every file on it. Refused while a run is going
 * and in the disk mode, like the PUT requests; the plate answers before it starts, and the work takes it about
 * three seconds.
 */
#define REQ_FORMAT          0x0Eu   /* OUT 0x40, no data, application only, wValue and wIndex 0 */

#define PUT_MAX_NAME        64u     /* bytes of a name: the data stage of one vendor request */
#define PUT_MAX_SIZE        4096u   /* bytes of a file: PROFILE_MAX_TEXT, the longest profile the application reads */

#define RESET_NORMAL        0       /* the loader starts the application */
#define RESET_LOADER        1       /* stay in the loader */

#define W25Q64_SIZE         0x800000u

#endif
