/*
 * Bluetooth of the debug build (make BTLOG=1): the log ring (fw/common/log.c) goes out in non-connectable
 * advertising for a computer that listens (tools/btlog.py). Broadcaster role only: no link, no pairing, no GATT,
 * nothing the plate accepts from the air.
 *
 * Every packet is one manufacturer-specific AD structure, no flags:
 *   8 + n | 0xFF | company 0xFFFF, LE | tag | pos, 3 bytes LE | new | n = 0..22 bytes of the ring
 * The tag is 'M' in bits 0-6; bit 7 is set when the ring had overwritten bytes not sent yet and the packet skips
 * ahead to the oldest one left. pos is the low 24 bits of the ring's byte counter (head) at the packet's first
 * byte. new is 1 when this start emptied the ring (a power-up, the log begins anew at 0) and 0 when the ring was
 * kept from before a reset, so that a receiver tells a new log from the old one sent again. A packet stays on the
 * air for PACKET_EVENTS advertising events, then the next one carries the bytes after it; with nothing new it
 * repeats its position with no bytes (n = 0).
 *
 * The library is the WCH one of vendor/wch/ble/ (wchble.lib V1.4, built by Keil), started the way the WCH
 * examples do it (EVT/EXAM/BLE: Broadcaster, HAL/MCU.c), with these differences:
 *   - the time the library counts comes from its own counter off the 32 MHz crystal (TMOS_TimerInit(NULL)), so
 *     neither the 32 kHz oscillators nor a timer of the board are taken from the firmware; the library does take
 *     the RTC, which this firmware does not use;
 *   - no bonding storage (SNVAddr 0), so no flash callbacks of ours for the library to write it through;
 *   - no sleep, no LED and key tasks, no temperature callback (ADC1 belongs to adc.c);
 *   - an error leaves the radio off and goes into the log instead of hanging in while (1).
 * The library's radio handlers live in the "highcode" input section, which fw/common/image.ld copies into RAM:
 * only the first 128 KB of this chip's flash read without wait states, and the application sits above them.
 */

#include <stdbool.h>
#include <stdint.h>

#include "ch32f20x.h"                   /* first: wchble.h then takes the SUCCESS, TRUE and NULL it misses */

/* The library's header is Keil's: its #pragma anon_unions asks for what C11, and so GCC, does anyway. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#include "wchble.h"
#pragma GCC diagnostic pop

#include "ble_log.h"
#include "board.h"
#include "log.h"
#include "mhp50.h"

#define ADV_INTERVAL        32u         /* 625 us units: 20 ms, the floor of a non-connectable event */
/* Advertising events per packet: a dongle that misses events loses bytes, and the receiver reports them as
 * [lost N bytes]; raise this until the logging comes through whole. With 3 the bench's CSR 4.0 dongle lost none
 * in a minute, and none through a burst either, where the gaps were the plate's own ring overwriting itself.
 * Three events of 20 ms carry at most 22 bytes, so the log may not run above about 370 bytes a second. */
#define PACKET_EVENTS       3u
#define POLL_PERIOD         8u          /* 625 us units: 5 ms, inside the 20 ms between two events */
#define COMPANY_ID          0xFFFFu     /* the Bluetooth SIG's company id for tests */
#define HEADER_LEN          9u          /* AD length and type, company, tag, pos, new */
#define DATA_MAX            (B_MAX_ADV_LEN - HEADER_LEN)
#define TAG_SKIPPED         0x80u
#define TAG                 'M'

/* The library's own RAM: the heap of the WCH examples and of the stock firmware. */
#define HEAP_SIZE           7168u
#define BUF_MAX_LEN         27u         /* no link is ever made: the examples' default */
#define BUF_NUMBER          5u
#define TX_NUM_EVENT        1u
#define CONNECT_NUMBER      ((1u & 3u) | (3u << 2))  /* as the Broadcaster example leaves it */
/* What TMOS_TimerInit(NULL) sets up itself: 32 MHz / 1024 of the crystal, which is a 50 ppm part. */
#define CLOCK_FREQUENCY     31250u
#define CLOCK_ACCURACY      50u
#define MAC_ADDR            0x1FFFF7E8u /* six bytes of the chip's MAC, as FLASH_GetMACAddress reads them */

#define CALIBRATION_PERIOD_MS   120000u /* BLE_CALIBRATION_PERIOD of the examples; one run takes < 10 ms */

#define START_DEVICE_EVT    0x0001u
#define POLL_EVT            0x0002u
#define CALIBRATION_EVT     0x2000u

/*
 * A word of the noinit area beside the ring, which image.ld puts after it: it holds the magic only when the RAM
 * survived, so a start that does not find it there is the start of a new log, the same test log_init() makes on
 * the ring's own magic word before the first line is written. The first start of a BTLOG image over a run of one
 * without it finds the word missing and the ring kept, and says the log is new when it is not; a receiver then
 * prints the kept ring once more.
 */
#define BTLOG_MAGIC         0x42544C47u /* "BTLG" */

static uint32_t __attribute__((section(".noinit.btlog"))) btlog_magic;

static __attribute__((aligned(4))) uint32_t heap[HEAP_SIZE / 4u];
static tmosTaskID log_task;
static bool log_new;                    /* this start emptied the ring: the packets say so */
static volatile uint32_t adv_events;    /* advertising events ended, counted by the link layer's callback */
static uint32_t sent_at;                /* adv_events when the packet on the air was handed to the library */
static uint32_t tx_pos;                 /* the ring's byte counter at the first byte of the packet on the air */
static uint32_t tx_n;                   /* ring bytes in it */
static uint8_t packet[B_MAX_ADV_LEN];

/* The packet of the ring's bytes from tx_pos up to head, at most DATA_MAX; returns its length. */
static uint8_t packet_fill(uint32_t head, bool skipped)
{
    const volatile struct log_ring *ring = &noinit.log;
    uint32_t n = head - tx_pos < DATA_MAX ? head - tx_pos : DATA_MAX;

    packet[0] = (uint8_t)(HEADER_LEN - 1u + n);
    packet[1] = GAP_ADTYPE_MANUFACTURER_SPECIFIC;
    packet[2] = (uint8_t)COMPANY_ID;
    packet[3] = (uint8_t)(COMPANY_ID >> 8);
    packet[4] = (uint8_t)(TAG | (skipped ? TAG_SKIPPED : 0u));
    packet[5] = (uint8_t)tx_pos;
    packet[6] = (uint8_t)(tx_pos >> 8);
    packet[7] = (uint8_t)(tx_pos >> 16);
    packet[8] = log_new ? 1u : 0u;
    for (uint32_t i = 0; i < n; i++) {
        packet[HEADER_LEN + i] = (uint8_t)ring->buf[(tx_pos + i) & (LOG_SIZE - 1u)];
    }
    tx_n = n;
    return (uint8_t)(HEADER_LEN + n);
}

/*
 * The packet on the air has been out PACKET_EVENTS times: the next one. GAP_UpdateAdvertisingData copies it into
 * the link layer at once, where GAPRole_SetParameter(GAPROLE_ADVERT_DATA) while advertising would restart the
 * advertising instead.
 */
static void packet_next(void)
{
    uint32_t head = ((const volatile struct log_ring *)&noinit.log)->head;
    bool skipped = false;
    uint8_t len;

    tx_pos += tx_n;
    if (head - tx_pos > LOG_SIZE) {
        tx_pos = head - LOG_SIZE;
        skipped = true;
    }
    len = packet_fill(head, skipped);
    if (GAP_UpdateAdvertisingData(log_task, TRUE, len, packet) != SUCCESS) {
        tx_n = 0;                       /* the old packet stays on the air; the next try starts from tx_pos again */
    }
    sent_at = adv_events;
}

/* The link layer calls this after every advertising event, from its interrupt: nothing here may log. */
static void adv_event_ended(uint32_t time_us)
{
    (void)time_us;
    adv_events++;
}

static void state_changed(gapRole_States_t state)
{
    switch (state & GAPROLE_STATE_ADV_MASK) {
    case GAPROLE_ADVERTISING:
        log_printf("ble: log advertising as '%c'\n", TAG);
        break;
    case GAPROLE_ERROR:
        log_printf("ble: GAP role error\n");
        break;
    default:
        break;
    }
}

static gapRolesBroadcasterCBs_t role_cbs = { state_changed, NULL };

/* Seed of the library's random numbers (SYS_GetSysTickCnt of the examples). */
static uint32_t random_seed(void)
{
    return SysTick->VAL;
}

static tmosEvents log_process_event(tmosTaskID task_id, tmosEvents events)
{
    (void)task_id;
    if (events & SYS_EVENT_MSG) {
        uint8_t *msg = tmos_msg_receive(log_task);

        if (msg != NULL) {
            tmos_msg_deallocate(msg);
        }
        return events ^ SYS_EVENT_MSG;
    }
    if (events & START_DEVICE_EVT) {
        GAPRole_BroadcasterStartDevice(&role_cbs);
        tmos_start_task(log_task, POLL_EVT, POLL_PERIOD);
        return events ^ START_DEVICE_EVT;
    }
    if (events & POLL_EVT) {
        if (adv_events - sent_at >= PACKET_EVENTS) {
            packet_next();
        }
        tmos_start_task(log_task, POLL_EVT, POLL_PERIOD);
        return events ^ POLL_EVT;
    }
    if (events & CALIBRATION_EVT) {
        BLE_RegInit();                  /* the radio against the drift of a plate that warms the board */
        tmos_start_task(log_task, CALIBRATION_EVT, MS1_TO_SYSTEM_TIME(CALIBRATION_PERIOD_MS));
        return events ^ CALIBRATION_EVT;
    }
    return 0;
}

/*
 * The two interrupts of the library (IRQ 47 and 48, unmasked in the NVIC by ble_log_init, as the WCH examples do
 * it). They are in RAM with the library's own handlers, for the wait states of the flash above 128 KB; their
 * priority stays where the reset leaves it, 0, which is where the examples leave it and where SysTick runs.
 */
void __attribute__((section("highcode"))) BB_IRQHandler(void)
{
    BB_IRQLibHandler();
}

void __attribute__((section("highcode"))) LLE_IRQHandler(void)
{
    LLE_IRQLibHandler();
}

/* Start the advertising of the ring from its oldest byte, as tools/mhp50.py log prints it. */
static void advertising_start(void)
{
    uint32_t head = ((const volatile struct log_ring *)&noinit.log)->head;
    uint8_t enable = TRUE;
    uint8_t type = GAP_ADTYPE_ADV_NONCONN_IND;
    uint8_t len;

    GAPRole_BroadcasterInit();
    log_task = TMOS_ProcessEventRegister(log_process_event);

    tx_pos = head > LOG_SIZE ? head - LOG_SIZE : 0;
    len = packet_fill(head, false);
    GAPRole_SetParameter(GAPROLE_ADV_EVENT_TYPE, sizeof(type), &type);
    GAPRole_SetParameter(GAPROLE_ADVERT_DATA, len, packet);
    GAPRole_SetParameter(GAPROLE_ADVERT_ENABLED, sizeof(enable), &enable);
    GAP_SetParamValue(TGAP_DISC_ADV_INT_MIN, ADV_INTERVAL);
    GAP_SetParamValue(TGAP_DISC_ADV_INT_MAX, ADV_INTERVAL);
    LL_AdvertiseEventRegister(adv_event_ended);

    tmos_set_event(log_task, START_DEVICE_EVT);
    tmos_start_task(log_task, CALIBRATION_EVT, MS1_TO_SYSTEM_TIME(CALIBRATION_PERIOD_MS));
}

void ble_log_init(void)
{
    const volatile uint8_t *mac = (const volatile uint8_t *)MAC_ADDR;
    bleConfig_t cfg;
    uint8_t status;

    log_new = btlog_magic != BTLOG_MAGIC;
    btlog_magic = BTLOG_MAGIC;

    if (!tmos_memcmp(VER_LIB, VER_FILE, sizeof(VER_FILE) - 1u)) {
        log_printf("ble: library %s does not match its header %s, Bluetooth off\n",
                   (const char *)VER_LIB, VER_FILE);
        return;
    }

    /* The 32 MHz crystal's capacitance and current, as the examples and the stock firmware set them. */
    OSC->HSE_CAL_CTRL = (OSC->HSE_CAL_CTRL & ~(0x07u << 28)) | (6u << 28) | (3u << 24);
    RCC->AHBPCENR |= RCC_CRCEN;         /* the library hashes with the CRC unit; module.c clocks it too */

    /* WCHBLE_Init of the examples. Fields left 0: SNVAddr and the flash callbacks (no bonds are stored),
     * idleCB (no sleep), tsCB and rcCB (no ADC and no 32 kHz oscillator to calibrate), staCB. */
    tmos_memset(&cfg, 0, sizeof(cfg));
    cfg.MEMAddr = (uint32_t)heap;       /* the whole RAM of this chip is inside the library's window */
    cfg.MEMLen = sizeof(heap);
    cfg.BufMaxLen = BUF_MAX_LEN;
    cfg.BufNumber = BUF_NUMBER;
    cfg.TxNumEvent = TX_NUM_EVENT;
    cfg.TxPower = LL_TX_POWEER_0_DBM;
    cfg.ConnectNumber = CONNECT_NUMBER;
    cfg.ClockFrequency = CLOCK_FREQUENCY;
    cfg.ClockAccuracy = CLOCK_ACCURACY;
    cfg.srandCB = random_seed;
    for (unsigned i = 0; i < sizeof(cfg.MacAddr); i++) {
        cfg.MacAddr[i] = mac[i];
    }
    status = BLE_LibInit(&cfg);
    if (status != SUCCESS) {
        log_printf("ble: BLE_LibInit error %u, Bluetooth off\n", (unsigned)status);
        return;
    }
    status = TMOS_TimerInit(NULL);      /* NULL: the library's own counter off the crystal */
    if (status != SUCCESS) {
        log_printf("ble: TMOS_TimerInit error %u, Bluetooth off\n", (unsigned)status);
        return;
    }
    NVIC_EnableIRQ(BB_IRQn);
    NVIC_EnableIRQ(LLE_IRQn);
    log_printf("ble: %s started, log %s\n", (const char *)VER_LIB, log_new ? "new" : "kept");

    advertising_start();
}

void ble_log_poll(void)
{
    TMOS_SystemProcess();
}
