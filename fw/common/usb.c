/*
 * USB device: EP0, the serial port of both images (CDC ACM, its bytes the SCPI_USB pipe of scpi_core.h), and the bulk
 * endpoints 2 and 3 of a class interface when the image has one. usb_poll() handles what the peripheral reports; the
 * loader polls it, the application runs it from the USB interrupt. The peripheral is the STM32F1-style USBD of the
 * CH32F20x: the endpoint registers EPnR, the packet memory (PMA) with 16-bit words on 32-bit addresses, WCH's
 * EXTEN_CTR for the pull-up and the speed. EPnR serves endpoint number n, in one direction.
 *
 * EPnR (usb_regs.h of the WCH example): CTR_RX and CTR_TX are cleared by writing 0 and left alone by writing 1;
 * DTOG_RX, DTOG_TX and the two STAT fields flip when 1 is written; the type, the address and KIND are plain bits;
 * SETUP is read-only. Every write below keeps the plain bits, writes 1 to a CTR bit it does not clear and writes 1 to
 * a toggle bit only to flip it.
 *
 * Now and then a write to EPnR does not take: seen on the plate as EP0's STAT still NAK after the write that set it
 * VALID, while EP2 had just finished a transaction (one EP0 write in about 5000 under disk reads, which left the host's
 * control transfer to time out). So every write is read back and made again, from the register as it reads then, until
 * the register holds what the write meant.
 */

#include <stdbool.h>
#include <stddef.h>

#include "usb.h"
#include "board.h"
#include "mhp50.h"
#include "scpi_core.h"

#define EP0_SIZE            64u
#define SETUP_SIZE          8u

/* ---- Registers ------------------------------------------------------------ */

#define USBD_BASE           0x40005C00u
#define USBD_PMA            0x40006000u

#define USBD_EPR(n)         (*(volatile uint32_t *)(USBD_BASE + 4u * (n)))
#define USBD_CNTR           (*(volatile uint32_t *)(USBD_BASE + 0x40u))
#define USBD_ISTR           (*(volatile uint32_t *)(USBD_BASE + 0x44u))
#define USBD_DADDR          (*(volatile uint32_t *)(USBD_BASE + 0x4Cu))
#define USBD_BTABLE         (*(volatile uint32_t *)(USBD_BASE + 0x50u))

#define CNTR_CTRM           0x8000u         /* interrupt on a finished transaction */
#define CNTR_RESETM         0x0400u         /* interrupt on a bus reset */
#define CNTR_PDWN           0x0002u
#define CNTR_FRES           0x0001u

#define ISTR_RESET          0x0400u
#define ISTR_FLAGS          0x7F00u         /* DOVR, ERR, WKUP, SUSP, RESET, SOF, ESOF: cleared by writing 0 */

#define DADDR_EF            0x0080u

#define EPR_CTR_RX          0x8000u
#define EPR_DTOG_RX         0x4000u
#define EPR_STAT_RX         0x3000u
#define EPR_SETUP           0x0800u
#define EPR_TYPE            0x0600u
#define EPR_BULK            0x0000u
#define EPR_CONTROL         0x0200u
#define EPR_INTERRUPT       0x0600u
#define EPR_KIND            0x0100u
#define EPR_CTR_TX          0x0080u
#define EPR_DTOG_TX         0x0040u
#define EPR_STAT_TX         0x0030u
#define EPR_EA              0x000Fu
#define EPR_PLAIN           (EPR_SETUP | EPR_TYPE | EPR_KIND | EPR_EA)

#define STAT_RX_DISABLED    0x0000u
#define STAT_RX_STALL       0x1000u
#define STAT_RX_NAK         0x2000u
#define STAT_RX_VALID       0x3000u
#define STAT_TX_DISABLED    0x0000u
#define STAT_TX_STALL       0x0010u
#define STAT_TX_NAK         0x0020u
#define STAT_TX_VALID       0x0030u

/*
 * Packet memory: the buffer table at 0, 8 bytes per endpoint (ADDR_TX, COUNT_TX, ADDR_RX, COUNT_RX at 0, 2, 4, 6),
 * then 64-byte buffers: EP0 RX, EP0 TX, one for each of the endpoints 1-5 (offsets in bytes of PMA, 2 bytes per 32-bit
 * word).
 */
#define PMA_TX_ADDR         0x80u
#define PMA_RX_ADDR         0x40u
#define PMA_TX_BTABLE_ADDR  0x00u
#define PMA_TX_BTABLE_COUNT 0x02u
#define PMA_RX_BTABLE_ADDR  0x04u
#define PMA_RX_BTABLE_COUNT 0x06u
#define PMA_BTABLE(n)       (8u * (n))
#define PMA_EP_BUF(n)       (PMA_TX_ADDR + 0x40u * (n))     /* EP1 0xC0 ... EP5 0x1C0, inside the 0x200 bytes */
#define RX_COUNT_64_BYTES   0x8400u         /* BL_SIZE = 1 (32-byte blocks), NUM_BLOCK = 1: 64 bytes */
#define RX_COUNT_MASK       0x03FFu

#define EP_LAST             5u
#define EP_NUM_MASK         0x0Fu
#define EP_DIR_IN           0x80u
#define PMA_SIZE            0x200u
#define CDC_PACKET          64u

_Static_assert(PMA_EP_BUF(EP_LAST) + CDC_PACKET <= PMA_SIZE, "the endpoint buffers do not fit the packet memory");

#define PMA_WORD(offset)    (*(volatile uint16_t *)(USBD_PMA + (uint32_t)(offset) * 2u))

/* ---- Protocol constants --------------------------------------------------- */

#define REQ_TYPE_STANDARD   0u
#define REQ_TYPE_CLASS      1u

#define BM_DIR_IN           0x80u
#define BM_RECIP_MASK       0x1Fu
#define BM_RECIP_DEVICE     0x00u
#define BM_RECIP_INTERFACE  0x01u
#define BM_RECIP_ENDPOINT   0x02u
#define BM_CLASS_OUT_IFACE  0x21u
#define EP0_IN_ADDRESS      0x80u

#define USB_GET_STATUS      0x00u
#define USB_CLEAR_FEATURE   0x01u
#define USB_SET_ADDRESS     0x05u
#define USB_GET_DESCRIPTOR  0x06u
#define USB_GET_CONFIG      0x08u
#define USB_SET_CONFIG      0x09u

#define DESCR_DEVICE        1u
#define DESCR_CONFIG        2u
#define DESCR_STRING        3u

#define FEATURE_ENDPOINT_HALT 0u

/* The class requests of CDC ACM to its communication interface (0). */
#define CDC_IFACE_COMM          0u
#define CDC_SET_LINE_CODING     0x20u
#define CDC_GET_LINE_CODING     0x21u
#define CDC_SET_CONTROL_LINE    0x22u
#define CDC_SEND_BREAK          0x23u
#define CDC_LINE_CODING_SIZE    7u

/* ---- Descriptors ---------------------------------------------------------- */

static const uint8_t device_descr[] = {
    0x12, DESCR_DEVICE,
    0x00, 0x02,                         /* bcdUSB 2.00, full speed: an interface association needs it */
    0xEF, 0x02, 0x01,                   /* functions in interface associations */
    EP0_SIZE,
    USB_VID & 0xFF, USB_VID >> 8,
    USB_PID & 0xFF, USB_PID >> 8,
    0x00, 0x01,                         /* bcdDevice 1.00 */
    0x01, 0x02, 0x00,                   /* manufacturer, product, no serial number */
    0x01,                               /* one configuration */
};

/* The serial port alone, the loader's. */
static const uint8_t config_descr[] = {
    0x09, DESCR_CONFIG, 9u + USB_CDC_DESCR_LEN, 0x00, USB_CDC_IFACES, 0x01, 0x00, 0x80, 0x32,  /* bus powered, 100 mA */
    USB_CDC_DESCR,
};

_Static_assert(sizeof config_descr == 9u + USB_CDC_DESCR_LEN, "the length of the serial port's descriptors");

static const uint8_t lang_descr[]    = {0x04, DESCR_STRING, 0x09, 0x04};
static const uint8_t manuf_descr[]   = {0x10, DESCR_STRING,
                                        'v', 0, 'v', 0, 'z', 0, 'v', 0, 'l', 0, 'a', 0, 'd', 0};
static const uint8_t loader_descr[]  = {0x1A, DESCR_STRING,
                                        'M', 0, 'H', 0, 'P', 0, '5', 0, '0', 0, ' ', 0,
                                        'l', 0, 'o', 0, 'a', 0, 'd', 0, 'e', 0, 'r', 0};
static const uint8_t app_descr[]     = {0x14, DESCR_STRING,
                                        'M', 0, 'H', 0, 'P', 0, '5', 0, '0', 0, ' ', 0,
                                        'a', 0, 'p', 0, 'p', 0};

static const uint8_t zero_status[2];
static const uint8_t halt_status[2] = {0x01, 0x00};

/* ---- State ---------------------------------------------------------------- */

enum ep0_state {
    EP0_IDLE,
    EP0_DATA_IN,                        /* the reply is on its way; the host's status OUT follows */
    EP0_DATA_OUT,                       /* SET_LINE_CODING waits for its data packet */
    EP0_STATUS_IN,                      /* a request without data: its zero-length status IN is on its way */
};

static enum ep0_state ep0_state;
static uint8_t configuration;
static bool address_pending;            /* SET_ADDRESS takes effect after its status stage */
static uint8_t new_address;
static uint8_t reply_buf[EP0_SIZE];

/* The reply being prepared by the request handlers. */
static const uint8_t *reply;
static uint16_t reply_len;

/* The reply of an IN request going out in packets of EP0_SIZE. */
static const uint8_t *ep0_data;
static uint16_t ep0_left;
static bool ep0_short;                  /* shorter than asked: a full last packet takes an empty one after it */
static bool ep0_more;                   /* another packet follows the one in the buffer */

/* 115200 baud, 8N1 until the host sets another; nothing here depends on it. */
static uint8_t line_coding[CDC_LINE_CODING_SIZE] = { 0x00, 0xC2, 0x01, 0x00, 0x00, 0x00, 0x08 };

static bool serial_in_busy;             /* a packet of the serial port's IN endpoint is on its way */
static bool serial_zlp;                 /* the last one was full: an empty one ends the reply if nothing follows */
static bool serial_out_waits;           /* the OUT endpoint NAKs until the input has room for a packet */

/* ---- Packet memory and endpoint registers --------------------------------- */

static void pma_write(uint16_t offset, const uint8_t *src, uint16_t len)
{
    for (uint16_t i = 0; i < len; i += 2) {
        uint16_t word = src[i];

        if (i + 1 < len) {
            word |= (uint16_t)(src[i + 1] << 8);
        }
        PMA_WORD(offset + i) = word;
    }
}

static void pma_read(uint16_t offset, uint8_t *dst, uint16_t len)
{
    for (uint16_t i = 0; i < len; i += 2) {
        uint16_t word = PMA_WORD(offset + i);

        dst[i] = (uint8_t)word;
        if (i + 1 < len) {
            dst[i + 1] = (uint8_t)(word >> 8);
        }
    }
}

/* Move the two STAT fields of endpoint n to the given values (STAT_RX_* and STAT_TX_*); nothing else changes. */
static void ep_set_status(unsigned n, uint16_t rx, uint16_t tx)
{
    for (;;) {
        uint16_t epr = (uint16_t)USBD_EPR(n);
        uint16_t flip = ((epr ^ rx) & EPR_STAT_RX) | ((epr ^ tx) & EPR_STAT_TX);

        if (flip == 0) {
            return;
        }
        USBD_EPR(n) = (epr & EPR_PLAIN) | EPR_CTR_RX | EPR_CTR_TX | flip;
        if ((uint16_t)USBD_EPR(n) & ~epr & (EPR_CTR_RX | EPR_CTR_TX)) {
            return;                     /* a transaction came right after the write and moved STAT itself */
        }
    }
}

static void ep0_set_status(uint16_t rx, uint16_t tx)
{
    ep_set_status(0, rx, tx);
}

/* Clear CTR_RX by writing 0 to it and 1 to CTR_TX, so that a CTR_TX set meanwhile survives. */
static void ep_clear_ctr_rx(unsigned n)
{
    uint16_t epr;

    while ((epr = (uint16_t)USBD_EPR(n)) & EPR_CTR_RX) {
        USBD_EPR(n) = (epr & EPR_PLAIN) | EPR_CTR_TX;
    }
}

static void ep_clear_ctr_tx(unsigned n)
{
    uint16_t epr;

    while ((epr = (uint16_t)USBD_EPR(n)) & EPR_CTR_TX) {
        USBD_EPR(n) = (epr & EPR_PLAIN) | EPR_CTR_RX;
    }
}

/* Bring the data toggles in mask (EPR_DTOG_RX, EPR_DTOG_TX) of endpoint n to DATA0. */
static void ep_reset_toggle(unsigned n, uint16_t mask)
{
    uint16_t epr;

    while ((epr = (uint16_t)USBD_EPR(n)) & mask) {
        USBD_EPR(n) = (epr & EPR_PLAIN) | EPR_CTR_RX | EPR_CTR_TX | (epr & mask);
    }
}

/* The type, KIND and the address of endpoint n; CTR, the toggles and STAT stay. */
static void ep_set_plain(unsigned n, uint16_t plain)
{
    while (((uint16_t)USBD_EPR(n) & (EPR_TYPE | EPR_KIND | EPR_EA)) != plain) {
        USBD_EPR(n) = EPR_CTR_RX | EPR_CTR_TX | plain;
    }
}

/* ---- Bulk endpoints ------------------------------------------------------- */

static bool ep_is_in(uint8_t ep)
{
    return (ep & EP_DIR_IN) != 0;
}

/* An endpoint address of an open endpoint: its number is 1-5 and its direction is not disabled. */
static bool ep_is_open(uint16_t ep)
{
    unsigned n = ep & EP_NUM_MASK;
    uint16_t epr;

    if ((ep & ~(EP_DIR_IN | EP_NUM_MASK)) != 0 || n == 0 || n > EP_LAST) {
        return false;
    }
    epr = (uint16_t)USBD_EPR(n);
    return (epr & EPR_EA) == n && (epr & (ep_is_in((uint8_t)ep) ? EPR_STAT_TX : EPR_STAT_RX)) != 0;
}

static bool ep_is_halted(uint8_t ep)
{
    uint16_t epr = (uint16_t)USBD_EPR(ep & EP_NUM_MASK);

    return ep_is_in(ep) ? (epr & EPR_STAT_TX) == STAT_TX_STALL : (epr & EPR_STAT_RX) == STAT_RX_STALL;
}

/* Every endpoint but EP0 disabled, its CTR flags cleared: the host deconfigured the device or reset the bus. */
static void ep_close_all(void)
{
    for (unsigned n = 1; n <= EP_LAST; n++) {
        uint16_t epr;

        while ((epr = (uint16_t)USBD_EPR(n)) & (EPR_CTR_RX | EPR_STAT_RX | EPR_CTR_TX | EPR_STAT_TX)) {
            USBD_EPR(n) = (epr & EPR_PLAIN) | (epr & (EPR_STAT_RX | EPR_STAT_TX));
        }
    }
}

/* The endpoint NAKs, its toggle at DATA0. */
static void ep_set_nak(uint8_t ep)
{
    unsigned n = ep & EP_NUM_MASK;

    if (ep_is_in(ep)) {
        ep_reset_toggle(n, EPR_DTOG_TX);
        ep_set_status(n, STAT_RX_DISABLED, STAT_TX_NAK);
    } else {
        ep_reset_toggle(n, EPR_DTOG_RX);
        ep_set_status(n, STAT_RX_NAK, STAT_TX_DISABLED);
    }
}

static void ep_open(uint8_t ep, uint16_t type)
{
    unsigned n = ep & EP_NUM_MASK;

    ep_set_plain(n, (uint16_t)(type | n));                  /* the type, address n */
    if (ep_is_in(ep)) {
        PMA_WORD(PMA_BTABLE(n) + PMA_TX_BTABLE_ADDR) = PMA_EP_BUF(n);
        PMA_WORD(PMA_BTABLE(n) + PMA_TX_BTABLE_COUNT) = 0;
    } else {
        PMA_WORD(PMA_BTABLE(n) + PMA_RX_BTABLE_ADDR) = PMA_EP_BUF(n);
        PMA_WORD(PMA_BTABLE(n) + PMA_RX_BTABLE_COUNT) = RX_COUNT_64_BYTES;
    }
    ep_set_nak(ep);
}

void usb_ep_open(uint8_t ep)
{
    ep_open(ep, EPR_BULK);
}

void usb_ep_send(uint8_t ep, const uint8_t *data, uint16_t len)
{
    unsigned n = ep & EP_NUM_MASK;

    if (!ep_is_open(ep)) {
        return;
    }
    pma_write(PMA_EP_BUF(n), data, len);
    PMA_WORD(PMA_BTABLE(n) + PMA_TX_BTABLE_COUNT) = len;
    ep_set_status(n, STAT_RX_DISABLED, STAT_TX_VALID);
}

void usb_ep_receive(uint8_t ep)
{
    if (!ep_is_open(ep)) {
        return;
    }
    ep_set_status(ep & EP_NUM_MASK, STAT_RX_VALID, STAT_TX_DISABLED);
}

uint16_t usb_ep_read(uint8_t ep, uint8_t *data)
{
    unsigned n = ep & EP_NUM_MASK;
    uint16_t len = PMA_WORD(PMA_BTABLE(n) + PMA_RX_BTABLE_COUNT) & RX_COUNT_MASK;

    pma_read(PMA_EP_BUF(n), data, len);
    return len;
}

void usb_ep_stall(uint8_t ep)
{
    if (!ep_is_open(ep)) {
        return;
    }
    if (ep_is_in(ep)) {
        ep_set_status(ep & EP_NUM_MASK, STAT_RX_DISABLED, STAT_TX_STALL);
    } else {
        ep_set_status(ep & EP_NUM_MASK, STAT_RX_STALL, STAT_TX_DISABLED);
    }
}

/* ---- Requests ------------------------------------------------------------- */

static void set_reply(const uint8_t *data, uint16_t len, uint16_t requested)
{
    reply = data;
    reply_len = len < requested ? len : requested;
}

/* The whole configuration descriptor of the image: its length and how many interfaces it has are in its header. */
static const uint8_t *config(void)
{
    return usb_config.config_descr != NULL ? usb_config.config_descr : config_descr;
}

static bool descriptor_request(const struct usb_setup *s)
{
    switch (s->wValue >> 8) {
    case DESCR_DEVICE:
        set_reply(device_descr, sizeof device_descr, s->wLength);
        return true;
    case DESCR_CONFIG:
        set_reply(config(), (uint16_t)(config()[2] | config()[3] << 8), s->wLength);
        return true;
    case DESCR_STRING:
        switch (s->wValue & 0xFF) {
        case 0:
            set_reply(lang_descr, sizeof lang_descr, s->wLength);
            return true;
        case 1:
            set_reply(manuf_descr, sizeof manuf_descr, s->wLength);
            return true;
        case 2:
            if (usb_config.mode == MODE_LOADER) {
                set_reply(loader_descr, sizeof loader_descr, s->wLength);
            } else {
                set_reply(app_descr, sizeof app_descr, s->wLength);
            }
            return true;
        }
        return false;
    }
    return false;
}

static bool status_request(const struct usb_setup *s)
{
    switch (s->bmRequestType & BM_RECIP_MASK) {
    case BM_RECIP_DEVICE:
        break;
    case BM_RECIP_INTERFACE:
        if (s->wIndex >= config()[4]) {
            return false;
        }
        break;
    case BM_RECIP_ENDPOINT:
        if (s->wIndex == 0 || s->wIndex == EP0_IN_ADDRESS) {
            break;
        }
        if (!ep_is_open(s->wIndex)) {
            return false;
        }
        set_reply(ep_is_halted((uint8_t)s->wIndex) ? halt_status : zero_status, sizeof halt_status, s->wLength);
        return true;
    default:
        return false;
    }
    set_reply(zero_status, sizeof zero_status, s->wLength);
    return true;
}

/*
 * CLEAR_FEATURE(ENDPOINT_HALT): EP0 has nothing to clear; the serial port's endpoints, never halted, only go back to
 * DATA0, keeping the packet they hold; an endpoint of the image's class goes back to NAK and DATA0.
 */
static bool clear_feature_request(const struct usb_setup *s)
{
    if ((s->bmRequestType & (BM_DIR_IN | BM_RECIP_MASK)) != BM_RECIP_ENDPOINT || s->wValue != FEATURE_ENDPOINT_HALT
        || s->wLength != 0) {
        return false;
    }
    if (s->wIndex == 0 || s->wIndex == EP0_IN_ADDRESS) {
        return true;
    }
    if (!ep_is_open(s->wIndex)) {
        return false;
    }
    if (s->wIndex == USB_EP_NOTIFY || s->wIndex == USB_EP_SERIAL_OUT || s->wIndex == USB_EP_SERIAL_IN) {
        ep_reset_toggle(s->wIndex & EP_NUM_MASK, ep_is_in((uint8_t)s->wIndex) ? EPR_DTOG_TX : EPR_DTOG_RX);
        return true;
    }
    ep_set_nak((uint8_t)s->wIndex);
    if (usb_config.halt_cleared != NULL) {
        usb_config.halt_cleared((uint8_t)s->wIndex);
    }
    return true;
}

/*
 * The requests of CDC ACM without a data stage from the host (SET_LINE_CODING has one, ep0_out() takes it): all of them
 * succeed, since a host that gets a STALL may refuse to open the port (Windows).
 */
static bool cdc_request(const struct usb_setup *s)
{
    bool in = (s->bmRequestType & BM_DIR_IN) != 0;

    switch (s->bRequest) {
    case CDC_GET_LINE_CODING:
        if (!in) {
            return false;
        }
        set_reply(line_coding, sizeof line_coding, s->wLength);
        return true;
    case CDC_SET_CONTROL_LINE:
    case CDC_SEND_BREAK:
        return !in;
    }
    return false;
}

/* A class request goes to the serial port or to the image's interface, once the host has set the configuration. */
static bool class_request(const struct usb_setup *s)
{
    uint16_t len = 0;

    if ((s->bmRequestType & BM_RECIP_MASK) != BM_RECIP_INTERFACE || configuration == 0) {
        return false;
    }
    if (s->wIndex == CDC_IFACE_COMM) {
        return cdc_request(s);
    }
    if (s->wIndex != USB_IFACE_IMAGE || usb_config.class_request == NULL
        || !usb_config.class_request(s, reply_buf, &len) || len > s->wLength) {
        return false;
    }
    set_reply(reply_buf, len, s->wLength);
    return true;
}

/* The serial port's IN endpoint takes the next packet of the output, or the empty one after a full packet; or idles. */
static void serial_send(void)
{
    uint8_t packet[CDC_PACKET];
    unsigned n = scpi_tx(SCPI_USB, packet, sizeof packet);

    if (n == 0 && !serial_zlp) {
        serial_in_busy = false;
        return;
    }
    usb_ep_send(USB_EP_SERIAL_IN, packet, (uint16_t)n);
    serial_zlp = n == CDC_PACKET;
    serial_in_busy = true;
}

/* The serial port's OUT endpoint takes the next packet when the input has room for a whole one, else it waits. */
static void serial_receive(void)
{
    serial_out_waits = scpi_rx_room(SCPI_USB) < CDC_PACKET;
    if (!serial_out_waits) {
        usb_ep_receive(USB_EP_SERIAL_OUT);
    }
}

/* A packet came in: the input had room for it when the endpoint took it. */
static void serial_received(void)
{
    uint8_t packet[CDC_PACKET];

    scpi_rx(SCPI_USB, packet, usb_ep_read(USB_EP_SERIAL_OUT, packet));
    serial_receive();
}

/* SET_CONFIGURATION 1: a host that sets it is a new one (a plug, a bus reset, a computer rebooted), so what the last
 * one left in the pipe is not for it. */
static void serial_start(void)
{
    ep_open(USB_EP_NOTIFY, EPR_INTERRUPT);
    ep_open(USB_EP_SERIAL_OUT, EPR_BULK);
    ep_open(USB_EP_SERIAL_IN, EPR_BULK);
    serial_in_busy = false;
    serial_zlp = false;
    scpi_reset(SCPI_USB);
    serial_receive();
}

void usb_serial_poll(void)
{
    uint32_t lock = usb_lock();

    if (configuration != 0) {
        if (!serial_in_busy) {
            serial_send();
        }
        if (serial_out_waits) {
            serial_receive();
        }
    }
    usb_unlock(lock);
}

static bool standard_request(const struct usb_setup *s)
{
    bool in = (s->bmRequestType & BM_DIR_IN) != 0;
    bool device = (s->bmRequestType & BM_RECIP_MASK) == BM_RECIP_DEVICE;

    switch (s->bRequest) {
    case USB_GET_STATUS:
        return in && s->wValue == 0 && status_request(s);
    case USB_CLEAR_FEATURE:
        return clear_feature_request(s);
    case USB_GET_DESCRIPTOR:
        return in && device && descriptor_request(s);
    case USB_SET_ADDRESS:
        if (in || !device || s->wValue > 127 || s->wIndex != 0 || s->wLength != 0) {
            return false;
        }
        new_address = (uint8_t)s->wValue;
        address_pending = true;
        return true;
    case USB_GET_CONFIG:
        if (!in || !device || s->wValue != 0 || s->wIndex != 0) {
            return false;
        }
        set_reply(&configuration, 1, s->wLength);
        return true;
    case USB_SET_CONFIG:
        if (in || !device || s->wValue > 1 || s->wIndex != 0 || s->wLength != 0) {
            return false;
        }
        configuration = (uint8_t)s->wValue;
        ep_close_all();
        if (configuration != 0) {
            serial_start();
            if (usb_config.configured != NULL) {
                usb_config.configured();
            }
        }
        return true;
    }
    return false;
}

/* ---- Control transfers ---------------------------------------------------- */

static void ep0_stall(void)
{
    ep0_state = EP0_IDLE;
    ep0_set_status(STAT_RX_STALL, STAT_TX_STALL);
}

/* The next packet of the reply into EP0's IN buffer. */
static void ep0_send(void)
{
    uint16_t n = ep0_left < EP0_SIZE ? ep0_left : EP0_SIZE;

    pma_write(PMA_TX_ADDR, ep0_data, n);
    PMA_WORD(PMA_TX_BTABLE_COUNT) = n;
    ep0_data += n;
    ep0_left -= n;
    ep0_more = ep0_left != 0 || (n == EP0_SIZE && ep0_short);
}

/* The reply set by the handlers goes out in the data stage of an IN request; any other request gets its status IN. */
static void ep0_answer(const struct usb_setup *s)
{
    if ((s->bmRequestType & BM_DIR_IN) && s->wLength != 0) {
        ep0_data = reply;
        ep0_left = reply_len;
        ep0_short = reply_len < s->wLength;
        ep0_send();
        ep0_state = EP0_DATA_IN;
    } else {
        PMA_WORD(PMA_TX_BTABLE_COUNT) = 0;
        ep0_state = EP0_STATUS_IN;
    }
    ep0_set_status(STAT_RX_VALID, STAT_TX_VALID);
}

static void ep0_setup(void)
{
    uint8_t raw[SETUP_SIZE];
    struct usb_setup s;
    unsigned type;
    bool ok;

    ep0_state = EP0_IDLE;
    ep0_set_status(STAT_RX_NAK, STAT_TX_NAK);
    if ((PMA_WORD(PMA_RX_BTABLE_COUNT) & RX_COUNT_MASK) != sizeof raw) {
        ep0_stall();
        return;
    }
    pma_read(PMA_RX_ADDR, raw, sizeof raw);
    s.bmRequestType = raw[0];
    s.bRequest = raw[1];
    s.wValue = (uint16_t)(raw[2] | (raw[3] << 8));
    s.wIndex = (uint16_t)(raw[4] | (raw[5] << 8));
    s.wLength = (uint16_t)(raw[6] | (raw[7] << 8));

    reply = NULL;
    reply_len = 0;
    address_pending = false;
    type = (s.bmRequestType >> 5) & 3u;

    /* The only request with a data stage from the host is SET_LINE_CODING: one packet, taken by ep0_out(). */
    if (!(s.bmRequestType & BM_DIR_IN) && s.wLength != 0) {
        if (s.bmRequestType != BM_CLASS_OUT_IFACE || s.bRequest != CDC_SET_LINE_CODING || s.wIndex != CDC_IFACE_COMM
            || s.wLength != CDC_LINE_CODING_SIZE || configuration == 0) {
            ep0_stall();
            return;
        }
        ep0_state = EP0_DATA_OUT;
        ep0_set_status(STAT_RX_VALID, STAT_TX_NAK);
        return;
    }
    switch (type) {
    case REQ_TYPE_STANDARD:
        ok = standard_request(&s);
        break;
    case REQ_TYPE_CLASS:
        ok = class_request(&s);
        break;
    default:
        ok = false;
        break;
    }
    if (!ok) {
        address_pending = false;
        ep0_stall();
        return;
    }
    ep0_answer(&s);
}

/* An OUT packet that is not a SETUP: the line coding of SET_LINE_CODING, or the status stage of a control read. */
static void ep0_out(void)
{
    if (ep0_state == EP0_DATA_OUT) {
        if ((PMA_WORD(PMA_RX_BTABLE_COUNT) & RX_COUNT_MASK) != sizeof line_coding) {
            ep0_stall();
            return;
        }
        pma_read(PMA_RX_ADDR, line_coding, sizeof line_coding);
        PMA_WORD(PMA_TX_BTABLE_COUNT) = 0;
        ep0_state = EP0_STATUS_IN;
        ep0_set_status(STAT_RX_VALID, STAT_TX_VALID);
        return;
    }
    if (ep0_state == EP0_DATA_IN) {
        ep0_state = EP0_IDLE;
    }
    ep0_set_status(STAT_RX_VALID, STAT_TX_NAK);
}

/* The host took the packet in the EP0 IN buffer. */
static void ep0_in_done(void)
{
    if (ep0_state == EP0_DATA_IN && ep0_more) {
        ep0_send();
        ep0_set_status(STAT_RX_VALID, STAT_TX_VALID);
        return;
    }
    if (ep0_state == EP0_STATUS_IN) {
        if (address_pending) {
            USBD_DADDR = DADDR_EF | new_address;
            address_pending = false;
        }
        ep0_state = EP0_IDLE;
    }
    ep0_set_status(STAT_RX_VALID, STAT_TX_NAK);
}

static void usb_bus_reset(void)
{
    USBD_BTABLE = 0;
    PMA_WORD(PMA_TX_BTABLE_ADDR) = PMA_TX_ADDR;
    PMA_WORD(PMA_TX_BTABLE_COUNT) = 0;
    PMA_WORD(PMA_RX_BTABLE_ADDR) = PMA_RX_ADDR;
    PMA_WORD(PMA_RX_BTABLE_COUNT) = RX_COUNT_64_BYTES;

    ep_set_plain(0, EPR_CONTROL);
    ep0_set_status(STAT_RX_VALID, STAT_TX_NAK);
    ep_close_all();
    USBD_DADDR = DADDR_EF;

    ep0_state = EP0_IDLE;
    configuration = 0;
    address_pending = false;
}

void usb_poll(void)
{
    uint32_t istr = USBD_ISTR;
    uint16_t epr;

    if (istr & ISTR_RESET) {
        USBD_ISTR = (uint16_t)~ISTR_RESET;
        usb_bus_reset();
    }
    istr &= ISTR_FLAGS & ~ISTR_RESET;
    if (istr) {
        USBD_ISTR = (uint16_t)~istr;    /* suspend, wake-up, SOF and the like: nothing to do */
    }

    epr = (uint16_t)USBD_EPR(0);
    if (epr & EPR_CTR_TX) {
        ep_clear_ctr_tx(0);
        ep0_in_done();
    }
    /*
     * A SETUP that comes while CTR_RX of the status OUT before it is still set is acknowledged and stored, yet this
     * USBD leaves SETUP clear (seen on the plate when a poll came 1.5 ms late: count 8, both toggles at 1). Where only
     * a zero-length status OUT can come, 8 bytes are that SETUP.
     */
    epr = (uint16_t)USBD_EPR(0);
    if (epr & EPR_CTR_RX) {
        ep_clear_ctr_rx(0);
        if ((epr & EPR_SETUP)
            || (ep0_state != EP0_DATA_OUT && (PMA_WORD(PMA_RX_BTABLE_COUNT) & RX_COUNT_MASK) == SETUP_SIZE)) {
            ep0_setup();
        } else {
            ep0_out();
        }
    }

    /* The serial port's endpoints are this file's; the image's class opens the others (usb_ep_open), so a transaction
     * on one has its transfer_done. The notification endpoint never sends. */
    for (unsigned n = 1; n <= EP_LAST; n++) {
        epr = (uint16_t)USBD_EPR(n);
        if (epr & EPR_CTR_TX) {
            ep_clear_ctr_tx(n);
            if ((n | EP_DIR_IN) == USB_EP_SERIAL_IN) {
                serial_send();
            } else {
                usb_config.transfer_done((uint8_t)(n | EP_DIR_IN));
            }
        }
        if (epr & EPR_CTR_RX) {
            ep_clear_ctr_rx(n);
            if (n == USB_EP_SERIAL_OUT) {
                serial_received();
            } else {
                usb_config.transfer_done((uint8_t)n);
            }
        }
    }
}

void usb_irq_enable(void)
{
    USBD_CNTR = CNTR_CTRM | CNTR_RESETM;
    NVIC_EnableIRQ(USB_LP_CAN1_RX0_IRQn);
}

uint32_t usb_lock(void)
{
    uint32_t primask;

    __asm volatile ("mrs %0, primask\n\tcpsid i" : "=r" (primask) : : "memory");
    return primask;
}

void usb_unlock(uint32_t lock)
{
    __asm volatile ("msr primask, %0" : : "r" (lock) : "memory");
}

void usb_init(void)
{
    RCC->CFGR0 = (RCC->CFGR0 & ~(3u << 22)) | (1u << 22);   /* USB clock: PLL / 2 = 48 MHz */
    RCC->APB1PCENR |= RCC_USBEN;
    RCC->APB2PCENR |= RCC_IOPAEN;
    /* Whatever the bootloader left in the peripheral (endpoints, BTABLE, address, CTR flags) goes with this. */
    RCC->APB1PRSTR |= RCC_USBRST;
    RCC->APB1PRSTR &= ~RCC_USBRST;

    /* Off the bus: pull-up off, the peripheral powered down and both data lines driven low (SE0). */
    EXTEN->EXTEN_CTR &= ~(EXTEN_USBD_PU_EN | EXTEN_USBD_LS);
    USBD_CNTR = CNTR_FRES | CNTR_PDWN;
    USBD_ISTR = 0;
    gpio_clear(GPIOA, 11);
    gpio_clear(GPIOA, 12);
    gpio_cfg(GPIOA, 11, GPIO_OUT_PP);
    gpio_cfg(GPIOA, 12, GPIO_OUT_PP);
    delay_ms(50);

    gpio_cfg(GPIOA, 11, GPIO_IN_FLOAT);
    gpio_cfg(GPIOA, 12, GPIO_IN_FLOAT);
    USBD_CNTR = CNTR_FRES;
    USBD_CNTR = 0;
    USBD_ISTR = 0;
    EXTEN->EXTEN_CTR |= EXTEN_USBD_PU_EN;                    /* connect, full speed (EXTEN_USBD_LS stays 0) */
}
