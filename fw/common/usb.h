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

/*
 * The serial port both images have: a CDC ACM function of two interfaces (0 and 1) under an interface association,
 * its notification endpoint 0x81 (interrupt, never armed) and its data endpoints 0x04 (OUT) and 0x85 (IN), bulk. Its
 * bytes are the SCPI_USB pipe of scpi_core.h. An image with an interface of its own puts this function first in its
 * configuration descriptor, its interface as number 2 after it, and uses endpoints 2 and 3.
 */
#define USB_CDC_IFACES      2u
#define USB_IFACE_IMAGE     2u              /* the interface of the image's own class */
#define USB_EP_NOTIFY       0x81u
#define USB_EP_SERIAL_OUT   0x04u
#define USB_EP_SERIAL_IN    0x85u
#define USB_CDC_DESCR_LEN   66u
#define USB_CDC_DESCR \
    0x08, 0x0B, 0x00, 0x02, 0x02, 0x02, 0x00, 0x00,     /* interface association: 0 and 1, CDC ACM */ \
    0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x02, 0x00, 0x00,   /* interface 0: communication, ACM, one endpoint */ \
    0x05, 0x24, 0x00, 0x10, 0x01,                       /* header: CDC 1.10 */ \
    0x05, 0x24, 0x01, 0x00, 0x01,                       /* call management: none, data on interface 1 */ \
    0x04, 0x24, 0x02, 0x02,                             /* ACM: line coding and control line state */ \
    0x05, 0x24, 0x06, 0x00, 0x01,                       /* union: 0 controls 1 */ \
    0x07, 0x05, USB_EP_NOTIFY, 0x03, 0x08, 0x00, 0x10,  /* interrupt IN, 8 bytes, 16 ms */ \
    0x09, 0x04, 0x01, 0x00, 0x02, 0x0A, 0x00, 0x00, 0x00,   /* interface 1: data, two endpoints */ \
    0x07, 0x05, USB_EP_SERIAL_OUT, 0x02, 0x40, 0x00, 0x00,  /* bulk OUT, 64 bytes */ \
    0x07, 0x05, USB_EP_SERIAL_IN, 0x02, 0x40, 0x00, 0x00    /* bulk IN, 64 bytes */

/*
 * What an image adds to the serial port: usb_config, which each image defines (fw/loader/main.c, fw/app/main.c). Every
 * callback may be NULL, except transfer_done once configured opens endpoints.
 *
 * An image with a class interface of its own gives the whole configuration descriptor and the class callbacks; usb.c
 * then answers SET_CONFIGURATION, GET_STATUS and CLEAR_FEATURE(ENDPOINT_HALT) for the interface's endpoints too.
 * Without a descriptor the configuration is the serial port alone.
 */
struct usb_config {
    uint8_t mode;                                   /* MODE_LOADER or MODE_APP: the product string */
    const uint8_t *config_descr;                    /* the whole configuration descriptor */
    /* SET_CONFIGURATION 1: open the endpoints (usb_ep_open) and start. */
    void (*configured)(void);
    /* A class request to interface USB_IFACE_IMAGE without a data stage from the host: fill reply (64 bytes), set
     * *len. */
    bool (*class_request)(const struct usb_setup *s, uint8_t *reply, uint16_t *len);
    /* Endpoint ep finished a transaction: an IN packet went out (ep & 0x80) or an OUT packet came in. */
    void (*transfer_done)(uint8_t ep);
    /* The host cleared the halt of endpoint ep: it NAKs again with its data toggle at DATA0. */
    void (*halt_cleared)(uint8_t ep);
};

extern const struct usb_config usb_config;

/* Disconnect from the bus, start the USB device peripheral and connect with full speed. */
void usb_init(void);

/* One pass over the peripheral's flags: bus reset, the control transfers of EP0 and the transactions of the other
 * endpoints. The loader calls it from its main loop, the application from the USB interrupt (usb_irq_enable). */
void usb_poll(void);

/*
 * From the main loop, after scpi_poll(): the serial port's IN endpoint, when idle, takes what the output has, and its
 * OUT endpoint, when it waits for room, takes packets again once the input has it. usb_poll() keeps both going
 * between the two, as long as there is something to send or room to receive.
 */
void usb_serial_poll(void);

/*
 * Run usb_poll() from the USB interrupt, on every finished transaction and bus reset. The flags of a transaction are
 * then cleared within microseconds: on this USBD a SETUP that comes while CTR_RX of the status OUT before it is still
 * set is stored without the SETUP flag (usb_poll() tells it by its 8 bytes), and a bulk OUT packet that comes then
 * lands with its byte count in EP0's buffer table entry. So nothing may hold interrupts off for longer than a few
 * microseconds (seen on the plate with a 1-Wire byte of 0.5 ms).
 */
void usb_irq_enable(void);

/* Mask all interrupts (PRIMASK), the USB one among them, around what the main context changes in the state the
 * interrupt uses. */
uint32_t usb_lock(void);
void usb_unlock(uint32_t lock);

/*
 * The bulk endpoints 2 and 3 of an image's class interface; ep is the endpoint address, 0x80 set for IN. Each one has
 * one direction and a 64-byte buffer. An endpoint NAKs until it is given a packet to send or allowed to receive one;
 * after a transaction it NAKs again until the class acts. Send, receive and stall do nothing to an endpoint that is
 * not open (a bus reset or SET_CONFIGURATION closed it).
 */
void usb_ep_open(uint8_t ep);                       /* bulk, NAK, DATA0 */
void usb_ep_send(uint8_t ep, const uint8_t *data, uint16_t len);
void usb_ep_receive(uint8_t ep);                    /* accept the next OUT packet */
uint16_t usb_ep_read(uint8_t ep, uint8_t *data);    /* the OUT packet that came in, up to 64 bytes */
void usb_ep_stall(uint8_t ep);

#endif
