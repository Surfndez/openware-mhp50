/* The probe's vendor USB protocol; tools/mhp50.py mirrors it. */
#ifndef PROBE_H
#define PROBE_H

#include <stdint.h>

#define APP_BASE            0x08010000u     /* where the Miniware bootloader starts the application */

#define USB_VID             0x1209
#define USB_PID             0x0003          /* pid.codes test range; 0x0001 and 0x0002 are the TS1C boards */

#define PROTOCOL_VERSION    1
#define MODE_PROBE          3

/* Reply to REQ_INFO, 16 bytes. */
struct info {
    char     magic[4];                      /* "MH50" */
    uint8_t  mode;                          /* MODE_PROBE */
    uint8_t  protocol;                      /* PROTOCOL_VERSION */
    uint8_t  reserved[2];
    uint32_t app_base;                      /* APP_BASE */
    uint32_t image_id;                      /* the build id, seconds since the epoch */
};

/*
 * Vendor requests on EP0, device recipient, IN only (bmRequestType 0xC0). The address of READ and SPI_READ is
 * (wIndex << 16) | wValue; wLength is at most 64 bytes. Every error is a STALL.
 */
#define REQ_INFO            0x00u   /* IN, 16 bytes: struct info */
#define REQ_READ            0x01u   /* IN, wLength bytes from any memory address */
#define REQ_SPI_READ        0x09u   /* IN, wLength bytes of the W25Q64 from a 24-bit address, command 0x03 over SPI1 */

#define W25Q64_SIZE         0x800000u

extern const uint32_t build_id;             /* main.c */

#endif
