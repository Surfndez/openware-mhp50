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
 * What an image adds to the requests usb.c answers itself (INFO, READ, CLEAR_FAULT, RESET). The
 * request callbacks return false for a STALL; every callback may be NULL, except transfer_done once configured
 * opens endpoints.
 *
 * An image with a class interface gives its configuration descriptor and the class callbacks; usb.c then
 * answers SET_CONFIGURATION, GET_STATUS and CLEAR_FEATURE(ENDPOINT_HALT) for the interface's endpoints. Without
 * a descriptor the configuration has one vendor-class interface and no endpoints besides EP0.
 */
struct usb_config {
    uint8_t mode;                                   /* MODE_LOADER or MODE_APP, reported by REQ_INFO */
    /* A vendor IN request: fill reply (64 bytes) and set *len, at most s->wLength. It runs in usb_work(), so it may
     * use what the interrupt must not (SPI1); EP0 NAKs until then. */
    bool (*in_request)(const struct usb_setup *s, uint8_t *reply, uint16_t *len);
    /* A vendor OUT request with its data (len bytes, at most 64). */
    bool (*out_request)(const struct usb_setup *s, const uint8_t *data, uint16_t len);

    const uint8_t *config_descr;                    /* the whole configuration descriptor, at most 64 bytes */
    /* SET_CONFIGURATION 1: open the endpoints (usb_ep_open) and start. */
    void (*configured)(void);
    /* A class request to the interface without a data stage from the host: fill reply (64 bytes), set *len. */
    bool (*class_request)(const struct usb_setup *s, uint8_t *reply, uint16_t *len);
    /* Endpoint ep finished a transaction: an IN packet went out (ep & 0x80) or an OUT packet came in. */
    void (*transfer_done)(uint8_t ep);
    /* The host cleared the halt of endpoint ep: it NAKs again with its data toggle at DATA0. */
    void (*halt_cleared)(uint8_t ep);
};

/* Disconnect from the bus, start the USB device peripheral and connect with full speed. */
void usb_init(const struct usb_config *config);

/* One pass over the peripheral's flags: bus reset, the control transfers of EP0 and the transactions of the other
 * endpoints. The loader calls it from its main loop, the application from the USB interrupt (usb_irq_enable). */
void usb_poll(void);

/*
 * Run usb_poll() from the USB interrupt, on every finished transaction and bus reset. The flags of a transaction are
 * then cleared within microseconds: on this USBD a SETUP that comes while CTR_RX of the status OUT before it is still
 * set is stored without the SETUP flag (usb_poll() tells it by its 8 bytes), and a bulk OUT packet that comes then
 * lands with its byte count in EP0's buffer table entry. So nothing may hold interrupts off for longer than a few
 * microseconds (seen on the plate with a 1-Wire byte of 0.5 ms).
 */
void usb_irq_enable(void);

/* Outside the interrupt (main loop, board_idle): answer a vendor IN request that waits for in_request. */
void usb_work(void);

/* Mask all interrupts (PRIMASK), the USB one among them, around what the main context changes in the state the
 * interrupt uses. */
uint32_t usb_lock(void);
void usb_unlock(uint32_t lock);

/*
 * Bulk endpoints 1-3 of a class interface; ep is the endpoint address, 0x80 set for IN. Each one has one direction
 * and a 64-byte buffer. An endpoint NAKs until it is given a packet to send or allowed to receive one; after a
 * transaction it NAKs again until the class acts. Send, receive and stall do nothing to an endpoint that is not open
 * (a bus reset or SET_CONFIGURATION closed it).
 */
void usb_ep_open(uint8_t ep);                       /* bulk, NAK, DATA0 */
void usb_ep_send(uint8_t ep, const uint8_t *data, uint16_t len);
void usb_ep_receive(uint8_t ep);                    /* accept the next OUT packet */
uint16_t usb_ep_read(uint8_t ep, uint8_t *data);    /* the OUT packet that came in, up to 64 bytes */
void usb_ep_stall(uint8_t ep);

#endif
