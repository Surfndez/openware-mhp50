/*
 * Memory map and what the loader, the application and the host tool share: the noinit RAM and the USB identity. The
 * commands of the USB serial port are fw/app/scpi.h.
 *
 * Keep in sync with: fw/common/image.ld, fw/loader/link.ld, fw/app/link.ld, tools/mhp50.py.
 */

#ifndef MHP50_H
#define MHP50_H

#include <stddef.h>
#include <stdint.h>

/* ---- Flash map ----------------------------------------------------------- */

#define LOADER_BASE         0x08010000u     /* the loader: what the application may rewrite, FLASh:WRITe of scpi.h */
#define APP_BASE            0x08012000u     /* the application: what the loader may rewrite */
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
    uint32_t            reset_flags;        /* RCC_RSTSCKR as the loader found it at this start, before clearing it */
};

#define BOOT_MAGIC          0x4C4F4144u     /* "LOAD" */
#define FAULT_MAGIC         0x464C5421u     /* "FLT!" */
#define LOG_MAGIC           0x4C4F4731u     /* "LOG1" */

/* Offsets inside struct noinit: fixed, so that a loader and an application built apart read each other's fields. */
#define NOINIT_FAULT_OFFSET 0x04u
#define NOINIT_LOG_OFFSET   0x34u           /* magic, head at +4, buf at +8 */
#define NOINIT_RESET_OFFSET 0x43Cu

_Static_assert(sizeof(struct noinit) <= NOINIT_SIZE, "struct noinit does not fit");
_Static_assert(offsetof(struct noinit, fault) == NOINIT_FAULT_OFFSET, "fault offset");
_Static_assert(offsetof(struct noinit, log) == NOINIT_LOG_OFFSET, "log offset");
_Static_assert(offsetof(struct noinit, reset_flags) == NOINIT_RESET_OFFSET, "reset flags offset");
_Static_assert(offsetof(struct log_ring, buf) == 8u, "log buf offset");
_Static_assert(sizeof(struct fault_record) == 48u, "fault record size");
_Static_assert((LOG_SIZE & (LOG_SIZE - 1u)) == 0u, "LOG_SIZE must be a power of two");

extern volatile struct noinit noinit;

/* ---- USB ------------------------------------------------------------------ */

#define USB_VID             0x1209
#define USB_PID             0x0003          /* pid.codes test range; 0x0001 and 0x0002 are the TS1C boards */

/* Which image runs: the product string of USB, SYSTem:INFO? and *IDN? of scpi.h. */
#define MODE_LOADER         1
#define MODE_APP            2

#endif
