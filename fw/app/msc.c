/*
 * The USB disk, as the stock application has it (docs/mhp50.md 1.9): one mass storage interface, class 08, subclass
 * 06 (SCSI), protocol 50 (Bulk-Only Transport), bulk EP2 IN and EP3 OUT of 64 bytes, LUN 0 only, 512 blocks of
 * 4096 bytes on the W25Q64 from W25Q_DISK_BASE; it is interface 2, after the two of the serial port of usb.c. A command
 * comes in a CBW on EP3, its data goes on EP2 (READ(10) and the other replies) or comes on EP3 (WRITE(10)), and a CSW
 * on EP2 ends it.
 *
 * The protocol runs inside usb_poll(), in the USB interrupt; the W25Q64 is read and written only by msc_work(), from
 * the main loop and board_idle(), because the display shares SPI1 and a block write takes tens of milliseconds.
 * READ(10) has msc_work() read a block of 4096 bytes into block[], which then goes out in 64 packets; WRITE(10)
 * collects a block there and has msc_work() write it (w25q_write_block). Meanwhile the host's packets wait in NAK.
 *
 * Where the host and the command disagree about the data stage (the thirteen cases of the BOT specification, 6.7),
 * the device moves what both agree on, stalls the host's pipe for the rest and reports it in the CSW: the residue,
 * and status 2 (phase error) where the directions or the sizes of READ(10) and WRITE(10) do not match.
 *
 * The disk is there only in the disk mode of the settings screen (msc_present()): while it is off every command but
 * INQUIRY and REQUEST SENSE says there is no medium, so the host and the plate never have the volume at once, and a
 * run, which cannot begin in that mode, writes its log with no host writing beside it. The firmware writes the volume
 * too (disk.c), and a host that has it mounted holds its FAT and root directory in a cache of its own:
 * msc_medium_changed() makes the next command fail with UNIT ATTENTION, which is how a removable medium tells a host
 * to throw that cache away and read the volume again. The mode is not stored: after a reset the plate is no disk.
 */

#include "msc.h"
#include "spi.h"
#include "usb.h"

#define EP_IN               0x82u
#define EP_OUT              0x03u
#define PACKET_SIZE         64u

/* Bulk-Only Transport 1.0 */
#define CBW_SIZE            31u
#define CBW_SIGNATURE       0x43425355u     /* "USBC" */
#define CBW_FLAG_IN         0x80u
#define CSW_SIZE            13u
#define CSW_SIGNATURE       0x53425355u     /* "USBS" */
#define CSW_GOOD            0u
#define CSW_FAILED          1u
#define CSW_PHASE_ERROR     2u
#define BOT_GET_MAX_LUN     0xFEu           /* IN 0xA1, one byte: the highest LUN */
#define BOT_RESET           0xFFu           /* OUT 0x21, no data */
#define BM_CLASS_IN_IFACE   0xA1u
#define BM_CLASS_OUT_IFACE  0x21u

/* SCSI operation codes */
#define SCSI_TEST_UNIT_READY        0x00u
#define SCSI_REQUEST_SENSE          0x03u
#define SCSI_INQUIRY                0x12u
#define SCSI_MODE_SENSE_6           0x1Au
#define SCSI_START_STOP_UNIT        0x1Bu
#define SCSI_PREVENT_ALLOW_REMOVAL  0x1Eu
#define SCSI_READ_FORMAT_CAPACITIES 0x23u
#define SCSI_READ_CAPACITY_10       0x25u
#define SCSI_READ_10                0x28u
#define SCSI_WRITE_10               0x2Au

/* Sense keys and additional sense codes (the qualifier is always 0) */
#define SENSE_NOT_READY             0x02u
#define SENSE_MEDIUM_ERROR          0x03u
#define SENSE_ILLEGAL_REQUEST       0x05u
#define SENSE_UNIT_ATTENTION        0x06u
#define ASC_WRITE_ERROR             0x0Cu
#define ASC_INVALID_OPCODE          0x20u
#define ASC_LBA_OUT_OF_RANGE        0x21u
#define ASC_INVALID_FIELD_IN_CDB    0x24u
#define ASC_MEDIUM_MAY_HAVE_CHANGED 0x28u   /* "not ready to ready change, medium may have changed" */
#define ASC_MEDIUM_NOT_PRESENT      0x3Au   /* "medium not present", the plate is out of the disk mode */

#define INQUIRY_EVPD                0x01u
#define REQUEST_SENSE_SIZE          18u
#define INQUIRY_SIZE                36u
#define FORMAT_CAPACITIES_SIZE      12u
#define READ_CAPACITY_SIZE          8u
#define MODE_SENSE_6_SIZE           4u
#define FORMATTED_MEDIA             0x02u   /* READ FORMAT CAPACITIES descriptor type */

#define CONFIG_LEN          (9u + USB_CDC_DESCR_LEN + 23u)

/* The serial port of usb.c, then the disk. */
const uint8_t msc_config_descr[] = {
    0x09, 0x02, CONFIG_LEN, 0x00, USB_CDC_IFACES + 1u, 0x01, 0x00, 0x80, 0x32,  /* bus powered, 100 mA */
    USB_CDC_DESCR,
    0x09, 0x04, USB_IFACE_IMAGE, 0x00, 0x02, 0x08, 0x06, 0x50, 0x00,   /* two endpoints, mass storage BOT */
    0x07, 0x05, EP_IN, 0x02, PACKET_SIZE, 0x00, 0x00,       /* bulk IN, 64 bytes */
    0x07, 0x05, EP_OUT, 0x02, PACKET_SIZE, 0x00, 0x00,      /* bulk OUT, 64 bytes */
};

/* INQUIRY bytes 8-35: vendor (8), product (16), revision (4). */
static const char inquiry_ids[] = "vvzvlad MHP50 disk      1.00";

_Static_assert(sizeof msc_config_descr == CONFIG_LEN, "wTotalLength");
_Static_assert(sizeof inquiry_ids - 1u == INQUIRY_SIZE - 8u, "INQUIRY identification");

enum stage {
    STAGE_CBW,                          /* EP3 waits for the next CBW */
    STAGE_DATA_IN,                      /* the command's data goes out on EP2 */
    STAGE_DATA_OUT,                     /* the blocks of WRITE(10) come in on EP3 */
    STAGE_HALT_IN,                      /* EP2 stalled after the data stage: the CSW once the host clears it */
    STAGE_CSW,                          /* the CSW is on its way */
    STAGE_RESET,                        /* a CBW that is not valid: both stalled until the host's reset recovery */
};

enum direction {
    DIR_NONE,
    DIR_IN,
    DIR_OUT,
};

/* What the command waits for from msc_work(). While a job is set the interrupt leaves block[] and cmd alone and keeps
 * a CBW that comes (after the host's reset recovery) in EP3's buffer, for msc_work() to take after the job. */
enum job {
    JOB_NONE,
    JOB_READ,                           /* fill block[] from cmd.address */
    JOB_WRITE,                          /* write block[] to cmd.address */
};

static enum stage stage;
static volatile enum job job;
static bool cbw_waiting;
static uint32_t epoch;                  /* counts the ends of commands by reset recovery and SET_CONFIGURATION */

/* The command in progress. */
static struct {
    uint32_t tag;
    uint32_t host_len;                  /* dCBWDataTransferLength */
    uint32_t len;                       /* bytes of the data stage the command moves */
    uint32_t moved;                     /* bytes of the data stage moved so far */
    uint32_t address;                   /* READ(10), WRITE(10): the W25Q64 address of the next byte */
    uint16_t fill;                      /* WRITE(10): bytes of the block collected so far; READ(10): sent so far */
    bool from_flash;                    /* the data in comes from the W25Q64, not from reply[] */
    uint8_t status;                     /* CSW status */
} cmd;

static uint8_t packet[PACKET_SIZE];     /* the CBW in, the CSW out */
static uint8_t reply[PACKET_SIZE];      /* the data of the commands other than READ(10) */
static uint8_t block[W25Q_BLOCK_SIZE];  /* one block of READ(10) or WRITE(10) */
static uint8_t sense_key;
static uint8_t sense_asc;
static uint32_t blocks_written;
static volatile bool medium_changed;    /* the firmware wrote the volume: tell the host once */
static volatile bool present;           /* the disk mode: the host has the volume; false at every start */

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

static uint16_t get_be16(const uint8_t *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* ---- SCSI ------------------------------------------------------------------- */

/* The command fails with CHECK CONDITION: status 1 in the CSW and the sense for the host's REQUEST SENSE. */
static enum direction fail(uint8_t key, uint8_t asc)
{
    sense_key = key;
    sense_asc = asc;
    cmd.status = CSW_FAILED;
    return DIR_NONE;
}

/* Data in from reply[]: size bytes, cut to the allocation length of the CDB. */
static enum direction reply_in(uint32_t size, uint32_t allocation)
{
    cmd.len = size < allocation ? size : allocation;
    return cmd.len != 0 ? DIR_IN : DIR_NONE;
}

static void clear_reply(unsigned size)
{
    for (unsigned i = 0; i < size; i++) {
        reply[i] = 0;
    }
}

/* READ(10) and WRITE(10): the blocks, inside the disk. */
static enum direction blocks(const uint8_t *cb)
{
    uint32_t lba = get_be32(cb + 2);
    uint32_t count = get_be16(cb + 7);

    if (lba >= W25Q_DISK_BLOCKS || count > W25Q_DISK_BLOCKS - lba) {
        return fail(SENSE_ILLEGAL_REQUEST, ASC_LBA_OUT_OF_RANGE);
    }
    cmd.address = W25Q_DISK_BASE + lba * W25Q_BLOCK_SIZE;
    cmd.len = count * W25Q_BLOCK_SIZE;
    if (count == 0) {
        return DIR_NONE;
    }
    if (cb[0] == SCSI_READ_10) {
        cmd.from_flash = true;
        cmd.fill = W25Q_BLOCK_SIZE;                     /* nothing in block[] yet */
        return DIR_IN;
    }
    cmd.fill = 0;
    return DIR_OUT;
}

/* Run the command block: fill reply[] or set up the blocks, return the direction of its data. */
static enum direction scsi(const uint8_t *cb)
{
    /* Out of the disk mode every command but the two below says there is no medium. Everything the host has
     * cached of this volume is stale after the firmware's write; reported once, on the first command after it, as a
     * removable medium reports a medium change. INQUIRY and REQUEST SENSE are left out: SPC has them answer whatever
     * the state of the device, so neither may be failed for this and neither takes it. */
    if (cb[0] != SCSI_REQUEST_SENSE && cb[0] != SCSI_INQUIRY) {
        sense_key = 0;
        sense_asc = 0;
        if (!present) {
            return fail(SENSE_NOT_READY, ASC_MEDIUM_NOT_PRESENT);
        }
        if (medium_changed) {
            medium_changed = false;
            return fail(SENSE_UNIT_ATTENTION, ASC_MEDIUM_MAY_HAVE_CHANGED);
        }
    }
    switch (cb[0]) {
    case SCSI_TEST_UNIT_READY:
    case SCSI_START_STOP_UNIT:
    case SCSI_PREVENT_ALLOW_REMOVAL:
        return DIR_NONE;
    case SCSI_REQUEST_SENSE:
        clear_reply(REQUEST_SENSE_SIZE);
        reply[0] = 0x70;                                /* current error, fixed format */
        reply[2] = sense_key;
        reply[7] = REQUEST_SENSE_SIZE - 8u;             /* additional sense length */
        reply[12] = sense_asc;
        sense_key = 0;
        sense_asc = 0;
        return reply_in(REQUEST_SENSE_SIZE, cb[4]);
    case SCSI_INQUIRY:
        if (cb[1] & INQUIRY_EVPD) {
            return fail(SENSE_ILLEGAL_REQUEST, ASC_INVALID_FIELD_IN_CDB);
        }
        clear_reply(8);
        reply[1] = 0x80;                                /* removable medium; byte 0: direct-access block device */
        reply[2] = 0x02;                                /* version */
        reply[3] = 0x02;                                /* response data format */
        reply[4] = INQUIRY_SIZE - 5u;                   /* additional length */
        for (unsigned i = 0; i < INQUIRY_SIZE - 8u; i++) {
            reply[8u + i] = (uint8_t)inquiry_ids[i];
        }
        return reply_in(INQUIRY_SIZE, get_be16(cb + 3));
    case SCSI_MODE_SENSE_6:
        clear_reply(MODE_SENSE_6_SIZE);                 /* header only: no block descriptors, no pages, writable */
        reply[0] = MODE_SENSE_6_SIZE - 1u;              /* mode data length */
        return reply_in(MODE_SENSE_6_SIZE, cb[4]);
    case SCSI_READ_FORMAT_CAPACITIES:
        put_be32(reply, 8);                             /* capacity list length: one descriptor */
        put_be32(reply + 4, W25Q_DISK_BLOCKS);
        put_be32(reply + 8, (uint32_t)FORMATTED_MEDIA << 24 | W25Q_BLOCK_SIZE);    /* type, block length in 3 bytes */
        return reply_in(FORMAT_CAPACITIES_SIZE, get_be16(cb + 7));
    case SCSI_READ_CAPACITY_10:
        put_be32(reply, W25Q_DISK_BLOCKS - 1u);         /* the last block */
        put_be32(reply + 4, W25Q_BLOCK_SIZE);
        return reply_in(READ_CAPACITY_SIZE, READ_CAPACITY_SIZE);
    case SCSI_WRITE_10:
        return blocks(cb);
    case SCSI_READ_10:
        return blocks(cb);
    }
    return fail(SENSE_ILLEGAL_REQUEST, ASC_INVALID_OPCODE);
}

/* ---- Bulk-Only Transport ------------------------------------------------------ */

static void send_csw(void)
{
    put_le32(packet, CSW_SIGNATURE);
    put_le32(packet + 4, cmd.tag);
    put_le32(packet + 8, cmd.host_len - cmd.moved);    /* the residue */
    packet[12] = cmd.status;
    usb_ep_send(EP_IN, packet, CSW_SIZE);
    stage = STAGE_CSW;
}

/* The data stage ends before the host's: stall the host's pipe, the CSW goes once the host has cleared it (IN) or
 * right away, to be read after the host has cleared the OUT pipe. */
static void halt_host_pipe(bool host_in)
{
    if (host_in) {
        usb_ep_stall(EP_IN);
        stage = STAGE_HALT_IN;
    } else {
        usb_ep_stall(EP_OUT);
        send_csw();
    }
}

static void send_next_in(void)
{
    uint32_t left = cmd.len - cmd.moved;
    uint16_t n = left < PACKET_SIZE ? (uint16_t)left : PACKET_SIZE;

    if (cmd.from_flash) {
        if (cmd.fill == W25Q_BLOCK_SIZE) {
            job = JOB_READ;
            return;
        }
        usb_ep_send(EP_IN, block + cmd.fill, n);
        cmd.fill += n;
    } else {
        usb_ep_send(EP_IN, reply + cmd.moved, n);
    }
    cmd.moved += n;
}

static void cbw_received(void)
{
    uint16_t n = usb_ep_read(EP_OUT, packet);
    bool host_in;
    enum direction dir;

    if (n != CBW_SIZE || get_le32(packet) != CBW_SIGNATURE || packet[14] == 0 || packet[14] > 16u) {
        usb_ep_stall(EP_IN);
        usb_ep_stall(EP_OUT);
        stage = STAGE_RESET;
        return;
    }
    cmd.tag = get_le32(packet + 4);
    cmd.host_len = get_le32(packet + 8);
    host_in = (packet[12] & CBW_FLAG_IN) != 0;
    cmd.len = 0;
    cmd.moved = 0;
    cmd.from_flash = false;
    cmd.status = CSW_GOOD;
    dir = scsi(packet + 15);

    if (cmd.host_len == 0) {                            /* cases 1-3 */
        if (dir != DIR_NONE) {
            cmd.status = CSW_PHASE_ERROR;
        }
        send_csw();
        return;
    }
    if (dir == DIR_NONE) {                              /* cases 4 and 9 */
        halt_host_pipe(host_in);
        return;
    }
    if (dir == DIR_IN && !cmd.from_flash && cmd.len > cmd.host_len) {
        cmd.len = cmd.host_len;                         /* a reply is cut to what the host takes */
    }
    if ((dir == DIR_IN) != host_in || cmd.len > cmd.host_len || (dir == DIR_OUT && cmd.len != cmd.host_len)) {
        cmd.status = CSW_PHASE_ERROR;                   /* cases 7, 8, 10, 11, 13 */
        halt_host_pipe(host_in);
        return;
    }
    if (dir == DIR_IN) {
        stage = STAGE_DATA_IN;
        send_next_in();
    } else {
        stage = STAGE_DATA_OUT;
        usb_ep_receive(EP_OUT);
    }
}

/* An IN packet of the data stage went out. */
static void data_in_done(void)
{
    if (cmd.moved < cmd.len) {
        send_next_in();
    } else if (cmd.moved < cmd.host_len && cmd.moved % PACKET_SIZE == 0) {
        halt_host_pipe(true);                           /* case 5 without a short packet to end the data */
    } else {
        send_csw();
    }
}

/* The data stage of WRITE(10) goes on, or the CSW ends it. */
static void data_out_next(void)
{
    if (cmd.moved >= cmd.len) {
        send_csw();
    } else {
        usb_ep_receive(EP_OUT);
    }
}

/* A packet of WRITE(10) came in; every full block goes to msc_work(). */
static void data_out_received(void)
{
    uint16_t n = usb_ep_read(EP_OUT, packet);

    for (uint16_t i = 0; i < n && cmd.fill < W25Q_BLOCK_SIZE; i++) {
        block[cmd.fill++] = packet[i];
    }
    cmd.moved += n;
    if (cmd.fill == W25Q_BLOCK_SIZE) {
        job = JOB_WRITE;
    } else {
        data_out_next();
    }
}

void msc_work(void)
{
    uint32_t lock = usb_lock();
    uint8_t what = job;
    uint32_t epoch_then = epoch;
    bool ok = true;

    usb_unlock(lock);
    if (what == JOB_READ) {
        w25q_read(cmd.address, block, W25Q_BLOCK_SIZE);
    } else if (what == JOB_WRITE) {
        /*
         * The medium is taken away between two blocks of a WRITE(10) the host began: present is read when the
         * command comes in, and the blocks after that would otherwise go into the volume the plate has taken back.
         */
        ok = present && w25q_write_block(cmd.address, block);
        if (ok) {
            blocks_written++;
        }
    } else {
        return;
    }

    lock = usb_lock();
    job = JOB_NONE;
    if (epoch == epoch_then) {
        cmd.address += W25Q_BLOCK_SIZE;
        cmd.fill = 0;
        if (what == JOB_READ) {
            send_next_in();
        } else {
            if (!ok) {
                if (present) {
                    fail(SENSE_MEDIUM_ERROR, ASC_WRITE_ERROR);
                } else {
                    fail(SENSE_NOT_READY, ASC_MEDIUM_NOT_PRESENT);
                }
            }
            data_out_next();
        }
    }
    if (cbw_waiting) {
        cbw_waiting = false;
        cbw_received();
    }
    usb_unlock(lock);
}

void msc_configured(void)
{
    usb_ep_open(EP_IN);
    usb_ep_open(EP_OUT);
    stage = STAGE_CBW;
    epoch++;
    cbw_waiting = false;
    usb_ep_receive(EP_OUT);
}

void msc_transfer_done(uint8_t ep)
{
    if (ep == EP_IN) {
        if (stage == STAGE_DATA_IN) {
            data_in_done();
        } else if (stage == STAGE_CSW) {
            stage = STAGE_CBW;
            usb_ep_receive(EP_OUT);
        }
    } else if (ep == EP_OUT) {
        if (stage == STAGE_CBW && job != JOB_NONE) {
            cbw_waiting = true;
        } else if (stage == STAGE_CBW) {
            cbw_received();
        } else if (stage == STAGE_DATA_OUT) {
            data_out_received();
        }
    }
}

void msc_halt_cleared(uint8_t ep)
{
    if (ep == EP_IN && stage == STAGE_HALT_IN) {
        send_csw();
    } else if (ep == EP_OUT && stage == STAGE_CBW) {
        usb_ep_receive(EP_OUT);
    }
}

/* Bulk-Only Mass Storage Reset keeps the stalls and the toggles; the host clears both pipes after it. */
bool msc_class_request(const struct usb_setup *s, uint8_t *data, uint16_t *len)
{
    if (s->bmRequestType == BM_CLASS_IN_IFACE && s->bRequest == BOT_GET_MAX_LUN && s->wValue == 0 && s->wLength == 1) {
        data[0] = 0;
        *len = 1;
        return true;
    }
    if (s->bmRequestType == BM_CLASS_OUT_IFACE && s->bRequest == BOT_RESET && s->wValue == 0 && s->wLength == 0) {
        stage = STAGE_CBW;
        epoch++;
        cbw_waiting = false;
        *len = 0;
        return true;
    }
    return false;
}

uint32_t msc_blocks_written(void)
{
    return blocks_written;
}

void msc_medium_changed(void)
{
    medium_changed = true;
}

void msc_present(bool on)
{
    present = on;
    medium_changed = true;                  /* so the next entry into the mode starts with a unit attention */
}
