/* USB PD messages of the sink of the plate, see pd_msg.h. */

#include "pd_msg.h"

#define HDR_REV_2_0         (1u << 6)   /* Spec Revision 01; port power role 0 (sink), port data role 0 (UFP) */

#define PDO_FIXED(mv, ma)   (((uint32_t)(mv) / 50u) << 10 | (uint32_t)(ma) / 10u)
#define SINK_HIGHER_CAP     (1u << 28)
#define SINK_USB_COMM       (1u << 26)

#define RDO_USB_COMM        (1u << 25)
#define RDO_NO_USB_SUSPEND  (1u << 24)

/* FIFO tokens, FUSB302B Table 41. */
#define TOKEN_SOP1          0x12u
#define TOKEN_SOP2          0x13u
#define TOKEN_PACKSYM       0x80u
#define TOKEN_JAM_CRC       0xFFu
#define TOKEN_EOP           0x14u
#define TOKEN_TXOFF         0xFEu
#define TOKEN_TXON          0xA1u

#define CRC32_POLY_REFLECTED 0xEDB88320u    /* 04C11DB7h, bit-reversed: the bytes go in bit 0 first */

const uint32_t pd_sink_pdos[PD_SINK_PDOS] = {
    PDO_FIXED(5000, 3000) | SINK_HIGHER_CAP | SINK_USB_COMM,
    PDO_FIXED(9000, 5000),
    PDO_FIXED(12000, 5000),
    PDO_FIXED(15000, 5000),
    PDO_FIXED(20000, 5000),
};

uint16_t pd_header(unsigned type, unsigned ndo, unsigned id)
{
    return (uint16_t)((ndo & 7u) << 12 | (id & 7u) << 9 | HDR_REV_2_0 | (type & 0x1Fu));
}

void pd_choose(const uint32_t *pdo, unsigned count, uint32_t max_mv, unsigned skip, struct pd_choice *out)
{
    uint32_t best = 0;

    if (count > PD_MAX_PDO) {
        count = PD_MAX_PDO;
    }
    out->pos = 0;
    out->mv = 0;
    out->ma = 0;
    for (unsigned i = 0; i < count; i++) {
        uint32_t mv = pd_pdo_mv(pdo[i]);
        uint32_t ma = pd_pdo_ma(pdo[i]);
        uint32_t power;

        if (i + 1u == skip || pd_pdo_kind(pdo[i]) != PD_PDO_FIXED || mv > max_mv) {
            continue;
        }
        if (ma > PD_REQUEST_MAX_MA) {
            ma = PD_REQUEST_MAX_MA;
        }
        power = mv * ma;
        if (out->pos == 0 || power > best || (power == best && mv < out->mv)) {
            out->pos = i + 1u;
            out->mv = mv;
            out->ma = ma;
            best = power;
        }
    }
    if (out->pos == 0 && count != 0 && skip != 1u) {
        uint32_t ma = pd_pdo_ma(pdo[0]);

        out->pos = 1;
        out->mv = pd_pdo_mv(pdo[0]);
        out->ma = ma < PD_REQUEST_MAX_MA ? ma : PD_REQUEST_MAX_MA;
    }
}

uint32_t pd_rdo(unsigned pos, uint32_t ma)
{
    uint32_t units = ma / 10u;

    return (uint32_t)(pos & 7u) << 28 | RDO_USB_COMM | RDO_NO_USB_SUSPEND | units << 10 | units;
}

uint32_t pd_crc32(const uint8_t *data, unsigned len)
{
    uint32_t crc = 0xFFFFFFFFu;

    for (unsigned i = 0; i < len; i++) {
        crc ^= data[i];
        for (unsigned b = 0; b < 8u; b++) {
            crc = crc & 1u ? crc >> 1 ^ CRC32_POLY_REFLECTED : crc >> 1;
        }
    }
    return ~crc;
}

bool pd_crc_ok(const uint8_t *packet, unsigned len)
{
    return len >= 4u && pd_crc32(packet, len - 4u) == pd_get32(&packet[len - 4u]);
}

unsigned pd_tx_bytes(uint8_t out[PD_TX_MAX], uint16_t header, const uint32_t *obj)
{
    unsigned ndo = pd_hdr_ndo(header);
    unsigned n = 0;

    out[n++] = TOKEN_SOP1;
    out[n++] = TOKEN_SOP1;
    out[n++] = TOKEN_SOP1;
    out[n++] = TOKEN_SOP2;
    out[n++] = (uint8_t)(TOKEN_PACKSYM | (2u + 4u * ndo));
    out[n++] = (uint8_t)header;
    out[n++] = (uint8_t)(header >> 8);
    for (unsigned i = 0; i < ndo; i++) {
        out[n++] = (uint8_t)obj[i];
        out[n++] = (uint8_t)(obj[i] >> 8);
        out[n++] = (uint8_t)(obj[i] >> 16);
        out[n++] = (uint8_t)(obj[i] >> 24);
    }
    out[n++] = TOKEN_JAM_CRC;
    out[n++] = TOKEN_EOP;
    out[n++] = TOKEN_TXOFF;
    out[n++] = TOKEN_TXON;
    return n;
}
