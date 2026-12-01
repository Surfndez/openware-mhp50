/*
 * Host test of fw/app/pd_msg.c (make pdtest): the header built and taken apart, the source PDOs read, the plate's one
 * choice rule on the source lists below, the request object and its bytes in the transmit FIFO, the Sink_Capabilities
 * objects, the CRC-32. The expected CRCs are zlib.crc32() of the same bytes, the GoodCRC one also the example of
 * USB PD 3.0 V2.0 Appendix A (packet data 0x0101, CRC 2FC51328h). Prints every failed check, exits 1 if any failed.
 */

#include <stdio.h>

#include "pd_msg.h"

static unsigned checks, failed;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        checks++;                                                                   \
        if (!(cond)) {                                                              \
            failed++;                                                               \
            printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond);               \
        }                                                                           \
    } while (0)

#define FIXED(mv, ma)       ((uint32_t)(mv) / 50u << 10 | (uint32_t)(ma) / 10u)
#define SRC_5V_FLAGS        0x2A000000u     /* the flags a source's PDO 1 carries: USB communications, unconstrained, DRD */
#define PPS_3V3_11V_3A      0xC0DC213Cu     /* augmented, PPS 3.3..11 V 3 A; read as a fixed PDO it would be 38.8 V 3.16 A */
#define PPS_3V3_21V_3A      0xC1A4213Cu
#define APDO_LIKE_20V_5A    0xC00641F4u     /* augmented, with the bits of a fixed 20 V 5 A below */
#define BATTERY_LIKE_20V_5A 0x400641F4u
#define VARIABLE_LIKE_20V_5A 0x800641F4u

#define COUNT(a)            (sizeof(a) / sizeof((a)[0]))

static void check_choice(const uint32_t *pdo, unsigned count, uint32_t max_mv, unsigned skip, unsigned pos,
                         uint32_t mv, uint32_t ma, int line)
{
    struct pd_choice c;

    pd_choose(pdo, count, max_mv, skip, &c);
    checks++;
    if (c.pos != pos || c.mv != mv || c.ma != ma) {
        failed++;
        printf("%s:%d: chose %u %umV %umA, expected %u %umV %umA\n", __FILE__, line, c.pos, (unsigned)c.mv,
               (unsigned)c.ma, pos, (unsigned)mv, (unsigned)ma);
    }
}

#define CHOICE(pdo, count, max_mv, skip, pos, mv, ma) check_choice(pdo, count, max_mv, skip, pos, mv, ma, __LINE__)

static void test_header(void)
{
    uint16_t caps = 0x57A1;         /* Source_Capabilities, 5 objects, id 3, source, revision 3.0, DFP */

    CHECK(pd_header(PD_DATA_REQUEST, 1, 0) == 0x1042);
    CHECK(pd_header(PD_DATA_REQUEST, 1, 5) == (0x1042 | 5u << 9));
    CHECK(pd_header(PD_DATA_REQUEST, 1, 8) == 0x1042);          /* the id is 3 bits */
    CHECK(pd_header(PD_CTRL_ACCEPT, 0, 0) == 0x0043);
    CHECK(pd_header(PD_CTRL_REJECT, 0, 0) == 0x0044);
    CHECK(pd_header(PD_CTRL_SOFT_RESET, 0, 0) == 0x004D);
    CHECK(pd_header(PD_DATA_SINK_CAP, 2, 0) == 0x2044);
    CHECK(pd_header(PD_DATA_SINK_CAP, 2, 7) == (0x2044 | 7u << 9));

    CHECK(pd_hdr_type(caps) == PD_DATA_SOURCE_CAP);
    CHECK(pd_hdr_ndo(caps) == 5);
    CHECK(pd_hdr_id(caps) == 3);
    CHECK(pd_hdr_rev(caps) == 2);
    CHECK(!pd_hdr_extended(caps));
    CHECK(pd_hdr_extended(caps | 0x8000u));
    CHECK(pd_hdr_type(0x0101) == PD_CTRL_GOODCRC && pd_hdr_ndo(0x0101) == 0 && pd_hdr_id(0x0101) == 0);
    CHECK(pd_hdr_type(0x0E46) == PD_CTRL_PS_RDY && pd_hdr_id(0x0E46) == 7);
}

static void test_pdo(void)
{
    uint32_t p5 = FIXED(5000, 3000) | SRC_5V_FLAGS;

    CHECK(p5 == 0x2A01912Cu);
    CHECK(pd_pdo_kind(p5) == PD_PDO_FIXED && pd_pdo_mv(p5) == 5000 && pd_pdo_ma(p5) == 3000);
    CHECK(pd_pdo_kind(FIXED(20000, 2250)) == PD_PDO_FIXED && pd_pdo_mv(FIXED(20000, 2250)) == 20000
          && pd_pdo_ma(FIXED(20000, 2250)) == 2250);
    CHECK(pd_pdo_kind(PPS_3V3_11V_3A) == PD_PDO_AUGMENTED);
    CHECK(pd_pdo_kind(BATTERY_LIKE_20V_5A) == PD_PDO_BATTERY);
    CHECK(pd_pdo_kind(VARIABLE_LIKE_20V_5A) == PD_PDO_VARIABLE);
}

static void test_choice(void)
{
    const uint32_t phone_5v[] = { FIXED(5000, 3000) | SRC_5V_FLAGS };
    const uint32_t phone_5v_2a[] = { FIXED(5000, 2000) | SRC_5V_FLAGS };
    const uint32_t src_5v_5a[] = { FIXED(5000, 5000) | SRC_5V_FLAGS };
    const uint32_t over_5a_first[] = { FIXED(5000, 6000) | SRC_5V_FLAGS };  /* PDO 1 above the current asked for */
    const uint32_t pd45[] = { FIXED(5000, 3000) | SRC_5V_FLAGS, FIXED(9000, 3000), FIXED(15000, 3000) };
    const uint32_t pd65[] = { FIXED(5000, 3000) | SRC_5V_FLAGS, FIXED(9000, 3000), FIXED(12000, 3000),
                              FIXED(15000, 3000), FIXED(20000, 3250) };
    /* a 100 W charger that lists its 65 W rail too: pd100 puts the weaker rail first, pd100_rev last */
    const uint32_t pd100[] = { FIXED(5000, 3000) | SRC_5V_FLAGS, FIXED(9000, 3000), FIXED(12000, 3000),
                               FIXED(15000, 3000), FIXED(20000, 3250), FIXED(20000, 5000) };
    const uint32_t pd100_rev[] = { FIXED(5000, 3000) | SRC_5V_FLAGS, FIXED(20000, 5000), FIXED(20000, 3250) };
    const uint32_t over_20v[] = { FIXED(5000, 3000) | SRC_5V_FLAGS, FIXED(9000, 3000), FIXED(28000, 5000) };
    const uint32_t over_20v_only[] = { FIXED(5000, 3000) | SRC_5V_FLAGS, FIXED(21000, 3000), FIXED(28000, 5000) };
    const uint32_t not_fixed[] = { FIXED(5000, 3000) | SRC_5V_FLAGS, BATTERY_LIKE_20V_5A, VARIABLE_LIKE_20V_5A,
                                   APDO_LIKE_20V_5A };
    const uint32_t with_pps[] = { FIXED(5000, 3000) | SRC_5V_FLAGS, FIXED(9000, 3000), PPS_3V3_21V_3A,
                                  PPS_3V3_11V_3A, APDO_LIKE_20V_5A };
    const uint32_t tie_9v_last[] = { FIXED(5000, 3000) | SRC_5V_FLAGS, FIXED(15000, 3000), FIXED(20000, 2250),
                                     FIXED(9000, 5000) };
    const uint32_t tie_9v_first[] = { FIXED(5000, 3000) | SRC_5V_FLAGS, FIXED(9000, 5000), FIXED(20000, 2250),
                                      FIXED(15000, 3000) };
    const uint32_t over_5a[] = { FIXED(5000, 3000) | SRC_5V_FLAGS, FIXED(20000, 6000) };
    /* the PDOs past the count look attractive: none of them may be read */
    const uint32_t past_one[] = { FIXED(5000, 2000) | SRC_5V_FLAGS, FIXED(20000, 5000) };
    const uint32_t eight[] = { FIXED(5000, 3000) | SRC_5V_FLAGS, FIXED(9000, 3000), FIXED(12000, 3000),
                               FIXED(15000, 3000), PPS_3V3_11V_3A, PPS_3V3_21V_3A, APDO_LIKE_20V_5A,
                               FIXED(20000, 5000) };

    /* the rule: the highest voltage x min(current, 5 A) among the fixed PDOs <= 20 V */
    CHOICE(phone_5v, COUNT(phone_5v), PD_MAX_MV, 0, 1, 5000, 3000);
    CHOICE(phone_5v_2a, COUNT(phone_5v_2a), PD_MAX_MV, 0, 1, 5000, 2000);
    CHOICE(src_5v_5a, COUNT(src_5v_5a), PD_MAX_MV, 0, 1, 5000, 5000);
    CHOICE(pd45, COUNT(pd45), PD_MAX_MV, 0, 3, 15000, 3000);
    CHOICE(pd65, COUNT(pd65), PD_MAX_MV, 0, 5, 20000, 3250);
    CHOICE(pd100, COUNT(pd100), PD_MAX_MV, 0, 6, 20000, 5000);              /* 100 W over the 65 W rail */
    CHOICE(pd100_rev, COUNT(pd100_rev), PD_MAX_MV, 0, 2, 20000, 5000);
    CHOICE(over_5a, COUNT(over_5a), PD_MAX_MV, 0, 2, 20000, 5000);          /* the current at most 5 A */

    /* a tie goes to the lower voltage, wherever it stands: 45 W at 9 V 5 A, 15 V 3 A and 20 V 2.25 A */
    CHOICE(tie_9v_last, COUNT(tie_9v_last), PD_MAX_MV, 0, 4, 9000, 5000);
    CHOICE(tie_9v_first, COUNT(tie_9v_first), PD_MAX_MV, 0, 2, 9000, 5000);

    /* the ceiling: nothing above 20 V, whatever it offers */
    CHOICE(over_20v, COUNT(over_20v), PD_MAX_MV, 0, 2, 9000, 3000);
    CHOICE(over_20v_only, COUNT(over_20v_only), PD_MAX_MV, 0, 1, 5000, 3000);
    CHOICE(pd100, COUNT(pd100), 12000, 0, 3, 12000, 3000);

    /* battery, variable and augmented objects are ignored, even with the bits of a tempting fixed 20 V 5 A */
    CHOICE(not_fixed, COUNT(not_fixed), PD_MAX_MV, 0, 1, 5000, 3000);
    CHOICE(with_pps, COUNT(with_pps), PD_MAX_MV, 0, 2, 9000, 3000);

    /* never past the count, and never past PD_MAX_PDO */
    CHOICE(past_one, 1, PD_MAX_MV, 0, 1, 5000, 2000);
    CHOICE(eight, COUNT(eight), PD_MAX_MV, 0, 4, 15000, 3000);
    CHOICE(eight, 7, PD_MAX_MV, 0, 4, 15000, 3000);
    CHOICE(eight, 8, PD_MAX_MV, 7, 4, 15000, 3000);
    CHOICE(pd100, 0, PD_MAX_MV, 0, 0, 0, 0);

    /* a rejected position is not asked for again until new caps: the next best is taken */
    CHOICE(pd100, COUNT(pd100), PD_MAX_MV, 6, 5, 20000, 3250);
    CHOICE(pd100, COUNT(pd100), PD_MAX_MV, 5, 6, 20000, 5000);
    CHOICE(pd65, COUNT(pd65), PD_MAX_MV, 5, 4, 15000, 3000);
    CHOICE(pd100, COUNT(pd100), PD_MAX_MV, 1, 6, 20000, 5000);
    CHOICE(pd45, COUNT(pd45), PD_MAX_MV, 3, 2, 9000, 3000);
    CHOICE(pd45, COUNT(pd45), PD_MAX_MV, 2, 3, 15000, 3000);
    CHOICE(phone_5v, COUNT(phone_5v), PD_MAX_MV, 1, 0, 0, 0);               /* nothing left to ask for */

    /* nothing qualifies: PDO 1, with its own voltage and min(its current, 5 A) */
    CHOICE(phone_5v, COUNT(phone_5v), 4000, 0, 1, 5000, 3000);
    CHOICE(src_5v_5a, COUNT(src_5v_5a), 4000, 0, 1, 5000, 5000);
    CHOICE(over_5a, COUNT(over_5a), 4000, 0, 1, 5000, 3000);
    CHOICE(over_5a_first, COUNT(over_5a_first), 4000, 0, 1, 5000, 5000);    /* the cap holds in this branch too */
    CHOICE(phone_5v, COUNT(phone_5v), 4000, 1, 0, 0, 0);
}

static void test_rdo(void)
{
    const uint8_t request[] = { 0x12, 0x12, 0x12, 0x13, 0x86, 0x42, 0x10, 0x2C, 0xB1, 0x04, 0x23,
                                0xFF, 0x14, 0xFE, 0xA1 };
    uint8_t buf[PD_TX_MAX];
    uint32_t rdo = pd_rdo(2, 3000);
    unsigned n = pd_tx_bytes(buf, pd_header(PD_DATA_REQUEST, 1, 0), &rdo);
    unsigned same = 0;

    CHECK(rdo == 0x2304B12Cu);
    CHECK(pd_rdo(1, 3000) == 0x1304B12Cu);
    CHECK(pd_rdo(5, 5000) == 0x5307D1F4u);
    CHECK(pd_rdo(1, 2000) == (1u << 28 | 3u << 24 | 200u << 10 | 200u));
    CHECK(n == sizeof(request));
    for (unsigned i = 0; i < n && i < sizeof(request); i++) {
        same += buf[i] == request[i];
    }
    CHECK(same == sizeof(request));
    CHECK(buf[7] == 0x2C && buf[8] == 0xB1 && buf[9] == 0x04 && buf[10] == 0x23);
}

static void test_sink_caps(void)
{
    uint8_t buf[PD_TX_MAX];
    unsigned n = pd_tx_bytes(buf, pd_header(PD_DATA_SINK_CAP, PD_SINK_PDOS, 0), pd_sink_pdos);

    CHECK(PD_SINK_PDOS == 5);
    CHECK(pd_sink_pdos[0] == 0x1401912Cu);
    CHECK(pd_sink_pdos[1] == 0x0002D1F4u);
    CHECK(pd_sink_pdos[2] == 0x0003C1F4u);
    CHECK(pd_sink_pdos[3] == 0x0004B1F4u);
    CHECK(pd_sink_pdos[4] == 0x000641F4u);
    CHECK(n == 4 + 1 + 2 + 20 + 4);
    CHECK(buf[4] == 0x96);                              /* PACKSYM, 22 bytes */
    CHECK(buf[5] == 0x44 && buf[6] == 0x50);
    CHECK(buf[7] == 0x2C && buf[8] == 0x91 && buf[9] == 0x01 && buf[10] == 0x14);
    CHECK(buf[11] == 0xF4 && buf[12] == 0xD1 && buf[13] == 0x02 && buf[14] == 0x00);
    CHECK(buf[15] == 0xF4 && buf[16] == 0xC1 && buf[17] == 0x03 && buf[18] == 0x00);
    CHECK(buf[19] == 0xF4 && buf[20] == 0xB1 && buf[21] == 0x04 && buf[22] == 0x00);
    CHECK(buf[23] == 0xF4 && buf[24] == 0x41 && buf[25] == 0x06 && buf[26] == 0x00);
    CHECK(buf[27] == 0xFF && buf[28] == 0x14 && buf[29] == 0xFE && buf[30] == 0xA1);

    n = pd_tx_bytes(buf, pd_header(PD_CTRL_SOFT_RESET, 0, 0), NULL);
    CHECK(n == 11 && buf[4] == 0x82 && buf[5] == 0x4D && buf[6] == 0x00 && buf[7] == 0xFF);
}

static void test_crc(void)
{
    const uint8_t check[] = "123456789";
    const uint8_t goodcrc[] = { 0x01, 0x01, 0x28, 0x13, 0xC5, 0x2F };     /* PD 3.0 Appendix A */
    const uint8_t request[] = { 0x42, 0x10, 0x2C, 0xB1, 0x04, 0x23 };
    const uint8_t accept[] = { 0x43, 0x00 };
    const uint8_t sink_caps[] = { 0x44, 0x50, 0x2C, 0x91, 0x01, 0x14, 0xF4, 0xD1, 0x02, 0x00, 0xF4, 0xC1, 0x03, 0x00,
                                  0xF4, 0xB1, 0x04, 0x00, 0xF4, 0x41, 0x06, 0x00 };
    /* Source_Capabilities 5 V 3 A, 9 V 3 A (header 0x21A1), its CRC 0xC3485CEB low byte first */
    uint8_t caps[] = { 0xA1, 0x21, 0x2C, 0x91, 0x01, 0x2A, 0x2C, 0xD1, 0x02, 0x00, 0xEB, 0x5C, 0x48, 0xC3 };

    CHECK(pd_crc32(check, 9) == 0xCBF43926u);
    CHECK(pd_crc32(goodcrc, 2) == 0x2FC51328u);
    CHECK(pd_crc_ok(goodcrc, sizeof(goodcrc)));
    CHECK(pd_crc32(request, sizeof(request)) == 0x7BC1AD91u);
    CHECK(pd_crc32(accept, sizeof(accept)) == 0x9A8D0E39u);
    CHECK(pd_crc32(sink_caps, sizeof(sink_caps)) == 0xD6BD01C6u);
    CHECK(pd_crc_ok(caps, sizeof(caps)));
    caps[3] ^= 0x04;                                    /* one bit off: a software I2C slip */
    CHECK(!pd_crc_ok(caps, sizeof(caps)));
    caps[3] ^= 0x04;
    caps[13] ^= 0x80;
    CHECK(!pd_crc_ok(caps, sizeof(caps)));
    CHECK(!pd_crc_ok(caps, 3));
}

int main(void)
{
    test_header();
    test_pdo();
    test_choice();
    test_rdo();
    test_sink_caps();
    test_crc();
    printf("pdtest: %u checks, %u failed\n", checks, failed);
    return failed != 0;
}
