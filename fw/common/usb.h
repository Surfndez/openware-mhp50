#ifndef USB_H
#define USB_H

#include <stdbool.h>
#include <stdint.h>

struct usb_setup {
    uint8_t  bmRequestType;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
};

/* The address of a vendor request: (wIndex << 16) | wValue. */
static inline uint32_t usb_setup_addr(const struct usb_setup *s)
{
    return ((uint32_t)s->wIndex << 16) | s->wValue;
}

/*
 * What an image adds to the requests usb.c answers itself (INFO, READ, CLEAR_FAULT, RESET). Both
 * callbacks return false for a STALL and may be NULL.
 */
struct usb_config {
    uint8_t mode;                                   /* MODE_LOADER or MODE_APP, reported by REQ_INFO */
    /* A vendor IN request: fill reply (64 bytes) and set *len, at most s->wLength. */
    bool (*in_request)(const struct usb_setup *s, uint8_t *reply, uint16_t *len);
    /* A vendor OUT request with its data (len bytes, at most 64). */
    bool (*out_request)(const struct usb_setup *s, const uint8_t *data, uint16_t len);
};

/* Disconnect from the bus, start the USB device peripheral and connect with full speed. */
void usb_init(const struct usb_config *config);

/* One pass over the peripheral's flags: bus reset and the control transfers of EP0; call it from the main loop. */
void usb_poll(void);

#endif
