/*
 * USB device: EP0, and the bulk endpoints 1-3 of a class interface when the image has one. usb_poll() handles what the
 * peripheral reports; the loader polls it, the application runs it from the USB interrupt. The peripheral is the
 * STM32F1-style USBD of the CH32F20x: the endpoint registers EPnR, the packet memory (PMA) with 16-bit words on 32-bit
 * addresses, WCH's EXTEN_CTR for the pull-up and the speed. EPnR serves endpoint number n.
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
#define EPR_CONTROL         0x0200u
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
 * then 64-byte buffers: EP0 RX, EP0 TX, one for each bulk endpoint (offsets in bytes of PMA, 2 bytes per 32-bit word).
 */
#define PMA_TX_ADDR         0x80u
#define PMA_RX_ADDR         0x40u
#define PMA_TX_BTABLE_ADDR  0x00u
#define PMA_TX_BTABLE_COUNT 0x02u
#define PMA_RX_BTABLE_ADDR  0x04u
#define PMA_RX_BTABLE_COUNT 0x06u
#define PMA_BTABLE(n)       (8u * (n))
#define PMA_EP_BUF(n)       (PMA_TX_ADDR + 0x40u * (n))     /* EP1 0xC0, EP2 0x100, EP3 0x140, below the 0x200 bytes */
#define RX_COUNT_64_BYTES   0x8400u         /* BL_SIZE = 1 (32-byte blocks), NUM_BLOCK = 1: 64 bytes */
#define RX_COUNT_MASK       0x03FFu

#define EP_BULK_LAST        3u
#define EP_NUM_MASK         0x0Fu
#define EP_DIR_IN           0x80u

#define PMA_WORD(offset)    (*(volatile uint16_t *)(USBD_PMA + (uint32_t)(offset) * 2u))

/* ---- Protocol constants --------------------------------------------------- */

#define REQ_TYPE_STANDARD   0u
#define REQ_TYPE_CLASS      1u
#define REQ_TYPE_VENDOR     2u

#define BM_DIR_IN           0x80u
#define BM_RECIP_MASK       0x1Fu
#define BM_RECIP_DEVICE     0x00u
#define BM_RECIP_INTERFACE  0x01u
#define BM_RECIP_ENDPOINT   0x02u
#define BM_VENDOR_IN_DEVICE 0xC0u
#define BM_VENDOR_OUT_DEVICE 0x40u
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

/* ---- Descriptors ---------------------------------------------------------- */

static const uint8_t device_descr[] = {
    0x12, DESCR_DEVICE,
    0x10, 0x01,                         /* bcdUSB 1.10 */
    0x00, 0x00, 0x00,                   /* class defined by the interface */
    EP0_SIZE,
    USB_VID & 0xFF, USB_VID >> 8,
    USB_PID & 0xFF, USB_PID >> 8,
    0x00, 0x01,                         /* bcdDevice 1.00 */
    0x01, 0x02, 0x00,                   /* manufacturer, product, no serial number */
    0x01,                               /* one configuration */
};

static const uint8_t config_descr[] = {
    0x09, DESCR_CONFIG, 0x12, 0x00, 0x01, 0x01, 0x00, 0x80, 0x32,   /* 18 bytes, bus powered, 100 mA */
    0x09, 0x04, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00,           /* interface 0, no endpoints, vendor class */
};

static const uint8_t lang_descr[]    = {0x04, DESCR_STRING, 0x09, 0x04};
static const uint8_t manuf_descr[]   = {0x10, DESCR_STRING,
                                        'v', 0, 'v', 0, 'z', 0, 'v', 0, 'l', 0, 'a', 0, 'd', 0};
static const uint8_t loader_descr[]  = {0x1A, DESCR_STRING,
                                        'M', 0, 'H', 0, 'P', 0, '5', 0, '0', 0, ' ', 0,
                                        'l', 0, 'o', 0, 'a', 0, 'd', 0, 'e', 0, 'r', 0};
static const uint8_t app_descr[]     = {0x14, DESCR_STRING,
                                        'M', 0, 'H', 0, 'P', 0, '5', 0, '0', 0, ' ', 0,
                                        'a', 0, 'p', 0, 'p', 0};

/* Every reply goes out as one EP0 packet. */
_Static_assert(sizeof device_descr < EP0_SIZE && sizeof config_descr < EP0_SIZE
               && sizeof loader_descr < EP0_SIZE && sizeof app_descr < EP0_SIZE,
               "a descriptor does not fit one EP0 packet");

static const uint8_t zero_status[2];
static const uint8_t halt_status[2] = {0x01, 0x00};

/* ---- State ---------------------------------------------------------------- */

enum ep0_state {
    EP0_IDLE,
    EP0_DATA_IN,                        /* the reply is on its way; the host's status OUT follows */
    EP0_DATA_OUT,                       /* a vendor OUT request waits for its data packet */
    EP0_STATUS_IN,                      /* a request without data: its zero-length status IN is on its way */
    EP0_DEFERRED,                       /* a vendor IN request waits for usb_work(); EP0 NAKs */
};

static enum ep0_state ep0_state;
static uint8_t configuration;
static bool address_pending;            /* SET_ADDRESS takes effect after its status stage */
static uint8_t new_address;
static uint8_t reply_buf[EP0_SIZE];
static struct info info_reply;
static const struct usb_config *usb_cfg;
static struct usb_setup out_setup;      /* the request that waits in EP0_DATA_OUT */
static bool reset_pending;              /* REQ_RESET takes effect after its status stage */
static bool reset_to_loader;
static uint32_t setup_count;            /* SETUPs so far: usb_work() answers only the request it took */
static struct usb_setup deferred;       /* the request of EP0_DEFERRED */
static uint8_t deferred_reply[EP0_SIZE];

/* The reply being prepared by the request handlers. */
static const uint8_t *reply;
static uint16_t reply_len;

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

/* An endpoint address of an open bulk endpoint: its number is 1-3 and its direction is not disabled. */
static bool ep_is_open(uint16_t ep)
{
    unsigned n = ep & EP_NUM_MASK;
    uint16_t epr;

    if ((ep & ~(EP_DIR_IN | EP_NUM_MASK)) != 0 || n == 0 || n > EP_BULK_LAST) {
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

/* Every bulk endpoint disabled, its CTR flags cleared: the host deconfigured the device or reset the bus. */
static void ep_close_all(void)
{
    for (unsigned n = 1; n <= EP_BULK_LAST; n++) {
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

void usb_ep_open(uint8_t ep)
{
    unsigned n = ep & EP_NUM_MASK;

    ep_set_plain(n, (uint16_t)n);                           /* bulk (type 0), address n */
    if (ep_is_in(ep)) {
        PMA_WORD(PMA_BTABLE(n) + PMA_TX_BTABLE_ADDR) = PMA_EP_BUF(n);
        PMA_WORD(PMA_BTABLE(n) + PMA_TX_BTABLE_COUNT) = 0;
    } else {
        PMA_WORD(PMA_BTABLE(n) + PMA_RX_BTABLE_ADDR) = PMA_EP_BUF(n);
        PMA_WORD(PMA_BTABLE(n) + PMA_RX_BTABLE_COUNT) = RX_COUNT_64_BYTES;
    }
    ep_set_nak(ep);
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

/* Byte-wise volatile copy: the source is flash, option bytes or any other mapped memory. */
static void read_memory(uint8_t *dst, uint32_t address, uint16_t len)
{
    const volatile uint8_t *src = (const volatile uint8_t *)address;

    for (uint16_t i = 0; i < len; i++) {
        dst[i] = src[i];
    }
}

static bool vendor_in_request(const struct usb_setup *s)
{
    uint32_t address = usb_setup_addr(s);

    switch (s->bRequest) {
    case REQ_INFO:
        info_reply.magic[0] = 'M';
        info_reply.magic[1] = 'H';
        info_reply.magic[2] = '5';
        info_reply.magic[3] = '0';
        info_reply.mode = usb_cfg->mode;
        info_reply.protocol = PROTOCOL_VERSION;
        info_reply.app_base = APP_BASE;
        info_reply.image_id = (uint32_t)vectors[VECTOR_ID_WORD];
        set_reply((const uint8_t *)&info_reply, sizeof info_reply, s->wLength);
        return true;
    case REQ_READ:
        read_memory(reply_buf, address, s->wLength);
        set_reply(reply_buf, s->wLength, s->wLength);
        return true;
    }
    if (usb_cfg->in_request != NULL) {
        deferred = *s;
        ep0_state = EP0_DEFERRED;
        return true;
    }
    return false;
}

/* A vendor OUT request, with its data stage if it has one (data is NULL and len 0 otherwise). */
static bool vendor_out_request(const struct usb_setup *s, const uint8_t *data, uint16_t len)
{
    if (s->bmRequestType != BM_VENDOR_OUT_DEVICE || s->wLength > EP0_SIZE) {
        return false;
    }
    switch (s->bRequest) {
    case REQ_CLEAR_FAULT:
        if (len != 0 || s->wValue != 0 || s->wIndex != 0) {
            return false;
        }
        noinit.fault.magic = 0;
        return true;
    case REQ_RESET:
        if (len != 0 || (s->wValue != RESET_NORMAL && s->wValue != RESET_LOADER) || s->wIndex != 0) {
            return false;
        }
        reset_to_loader = s->wValue == RESET_LOADER;
        reset_pending = true;
        return true;
    }
    return usb_cfg->out_request != NULL && usb_cfg->out_request(s, data, len);
}

static bool vendor_request(const struct usb_setup *s)
{
    if (s->bmRequestType == BM_VENDOR_IN_DEVICE && s->wLength <= EP0_SIZE) {
        return vendor_in_request(s);
    }
    return vendor_out_request(s, NULL, 0);
}

static bool descriptor_request(const struct usb_setup *s)
{
    switch (s->wValue >> 8) {
    case DESCR_DEVICE:
        set_reply(device_descr, sizeof device_descr, s->wLength);
        return true;
    case DESCR_CONFIG:
        if (usb_cfg->config_descr != NULL) {
            set_reply(usb_cfg->config_descr, (uint16_t)(usb_cfg->config_descr[2] | usb_cfg->config_descr[3] << 8),
                      s->wLength);
        } else {
            set_reply(config_descr, sizeof config_descr, s->wLength);
        }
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
            if (usb_cfg->mode == MODE_LOADER) {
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
        if (s->wIndex != 0) {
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

/* CLEAR_FEATURE(ENDPOINT_HALT): EP0 has nothing to clear, a bulk endpoint goes back to NAK and DATA0. */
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
    ep_set_nak((uint8_t)s->wIndex);
    if (usb_cfg->halt_cleared != NULL) {
        usb_cfg->halt_cleared((uint8_t)s->wIndex);
    }
    return true;
}

/* A class request goes to the interface of the image's configuration, once the host has set it. */
static bool class_request(const struct usb_setup *s)
{
    uint16_t len = 0;

    if ((s->bmRequestType & BM_RECIP_MASK) != BM_RECIP_INTERFACE || s->wIndex != 0 || configuration == 0
        || usb_cfg->class_request == NULL || !usb_cfg->class_request(s, reply_buf, &len) || len > s->wLength) {
        return false;
    }
    set_reply(reply_buf, len, s->wLength);
    return true;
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
        if (configuration != 0 && usb_cfg->configured != NULL) {
            usb_cfg->configured();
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

/* The reply set by the handlers goes out in the data stage of an IN request; any other request gets its status IN. */
static void ep0_answer(const struct usb_setup *s)
{
    if ((s->bmRequestType & BM_DIR_IN) && s->wLength != 0) {
        pma_write(PMA_TX_ADDR, reply, reply_len);
        PMA_WORD(PMA_TX_BTABLE_COUNT) = reply_len;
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

    setup_count++;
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
    reset_pending = false;
    type = (s.bmRequestType >> 5) & 3u;

    /* The data stage of a vendor OUT request is one packet; the request runs once the data is in. */
    if (!(s.bmRequestType & BM_DIR_IN) && s.wLength != 0) {
        if (type != REQ_TYPE_VENDOR || s.wLength > EP0_SIZE) {
            ep0_stall();
            return;
        }
        out_setup = s;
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
    case REQ_TYPE_VENDOR:
        ok = vendor_request(&s);
        break;
    default:
        ok = false;
        break;
    }
    if (!ok) {
        address_pending = false;
        reset_pending = false;
        ep0_stall();
        return;
    }
    if (ep0_state != EP0_DEFERRED) {
        ep0_answer(&s);
    }
}

/* An OUT packet that is not a SETUP: the data of a control write, or the status stage of a control read. */
static void ep0_out(void)
{
    if (ep0_state == EP0_DATA_OUT) {
        uint8_t data[EP0_SIZE];
        uint16_t len = PMA_WORD(PMA_RX_BTABLE_COUNT) & RX_COUNT_MASK;

        if (len != out_setup.wLength) {
            ep0_stall();
            return;
        }
        pma_read(PMA_RX_ADDR, data, len);
        if (!vendor_out_request(&out_setup, data, len)) {
            ep0_stall();
            return;
        }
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
    if (ep0_state == EP0_STATUS_IN) {
        if (address_pending) {
            USBD_DADDR = DADDR_EF | new_address;
            address_pending = false;
        }
        if (reset_pending) {
            board_reset(reset_to_loader);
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
    reset_pending = false;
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

    /* Only the class callbacks open these endpoints (usb_ep_open), so a transaction on one has its transfer_done. */
    for (unsigned n = 1; n <= EP_BULK_LAST; n++) {
        epr = (uint16_t)USBD_EPR(n);
        if (epr & EPR_CTR_TX) {
            ep_clear_ctr_tx(n);
            usb_cfg->transfer_done((uint8_t)(n | EP_DIR_IN));
        }
        if (epr & EPR_CTR_RX) {
            ep_clear_ctr_rx(n);
            usb_cfg->transfer_done((uint8_t)n);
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

void usb_work(void)
{
    struct usb_setup s;
    uint32_t count, lock;
    uint16_t len = 0;
    bool ok;

    lock = usb_lock();
    ok = ep0_state == EP0_DEFERRED;
    s = deferred;
    count = setup_count;
    usb_unlock(lock);
    if (!ok) {
        return;
    }
    ok = usb_cfg->in_request(&s, deferred_reply, &len) && len <= s.wLength;

    /* The host may have given up on the request meanwhile, or reset the bus: then the reply is dropped. */
    lock = usb_lock();
    if (ep0_state == EP0_DEFERRED && setup_count == count) {
        if (ok) {
            set_reply(deferred_reply, len, s.wLength);
            ep0_answer(&s);
        } else {
            ep0_stall();
        }
    }
    usb_unlock(lock);
}

void usb_init(const struct usb_config *config)
{
    usb_cfg = config;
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
