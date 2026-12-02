/*
 * USB PD sink of the plate: the USB-C controller ET7301B, a clone of the FUSB302B with the same register map, on a
 * software I2C bus: PB6 = SCL, PB7 = SDA, 7-bit address 0x22 (the stock's fusb302_init 0x0801BD24). INT_N is PB4, an
 * input with the pull-up, read in the tick. The plate is only a sink, so Switches0 never gets PU_EN1/PU_EN2 (bits
 * 7:6, a pull-up on CC) or VCONN_CC1/CC2 (bits 5:4, VCONN on CC): the values written here have PDWN1 and PDWN2 (Rd)
 * and one measure bit, nothing else. The machine is the sink of the owner's TS1C station and iron, retargeted to this
 * board; where the two boards differed, the iron's behaviour is the one kept.
 *
 * Where it runs. pd_init() is blocking, once, at the start; everything after pd_start() runs in the TIM4 interrupt,
 * every 1 ms. TIM4 is the only free timer: TIM1 is the backlight, TIM2 the fan tachometer, TIM3 the heater PWM, TIM5
 * the fan PWM. Its compare outputs are never enabled: TIM4_CH1 and CH2 are PB6 and PB7, the I2C pins of this very
 * chip, and CH3 is PB8, the buzzer. Its NVIC priority is 15, the lowest of this MCU's four priority bits, while every
 * other interrupt is at the 0 it has from the reset (systick_start() puts SysTick, which the Miniware bootloader
 * leaves at the lowest priority, back at it): SysTick, which meters the heater's PWM bursts, and USB preempt this
 * interrupt, and it preempts the main loop. What the tick must not interrupt at all is a 1-Wire bit slot, and
 * module.c holds it out of those (pd_hold()). The main loop would not do: one exchange over this software I2C takes
 * milliseconds, and a source that does not get the Request within tSenderResponse, 24 ms at its shortest, sends Hard
 * Reset. A tick with nothing to do takes a few microseconds: the chip is served only while INT_N is low or a timer of
 * the state machine is due. The clock is the millisecond count of SysTick_Handler (board_ms()), which cannot move
 * under this interrupt, only above it. The interrupt does not log (log.c has no lock): it queues events, a code and up
 * to three numbers, in a ring of 16 that pd_poll() prints from the main loop.
 *
 * The chip: Power 0x0F (everything on, also after transmitting), Control3 0x07 (3 automatic retries, no automatic
 * soft or hard reset), only I_ALERT, I_COLLISION, I_RETRYFAIL, I_TXSENT, I_SOFTRST, I_HARDRST and I_GCRCSENT
 * unmasked; Control1 and Control2 keep their reset values (no SOP' or SOP'', no toggling). Both CC lines keep their
 * Rd; the CC taken is the one with the higher BC_LVL, from 1 up, measured 1 ms or more after MEAS_CC, and the search
 * never gives up: a charger may be plugged into the plate at any time. Every service reads the 7 registers from
 * Status0a on (the interrupt ones clear on reading), then: a hard reset first, nothing else; the outcome of the
 * message in flight (I_TXSENT, I_RETRYFAIL) before the receive FIFO, since the answer to that message comes after its
 * GoodCRC; the FIFO drained to RX_EMPTY (no RX_FLUSH after a packet), each packet's CRC-32 checked here, which also
 * catches a slip of the software I2C; a collision last: the message went nowhere and is sent once more. A message
 * whose I_TXSENT, I_RETRYFAIL or I_COLLISION has not come in 10 ms failed.
 *
 * The protocol, revision 2.0 whatever the source's: Source_Capabilities -> Request -> Accept -> PS_RDY; Get_Sink_Cap
 * answered with Sink_Capabilities; DR_Swap, PR_Swap, VCONN_Swap, GotoMin and Get_Source_Cap rejected; Ping, BIST and
 * Vendor_Defined ignored; GoodCRC and a repeated MessageID dropped; anything else dropped with a log line (the
 * specification would send Soft_Reset). No caps in 620 ms: one Soft_Reset, then no PD; no Accept in 30 ms or no PS_RDY
 * in 550 ms: Soft_Reset. Never Hard Reset: it takes VBUS to 0 V, which is the plate's own power on USB-C. After Reject
 * the PDO is not asked for again until new caps; after Wait the Request goes again in 100 ms. Two failed transitions
 * above 5 V: 5 V only until the reset. Without PD the interrupt stays alive: late caps, a source's Soft_Reset, and a
 * taken CC whose Rp is gone (the plug turned over, or the source left) are all still taken.
 *
 * What it asks for: the rule of pd_choose(), the most watts among the fixed PDOs up to 20 V at up to 5 A (docs/SPEC.md
 * 1). Unlike the iron, the plate has no reason to hold itself at 5 V, so nothing but the latch of two failed
 * transitions bars the higher voltages. The contract is the machine's own: it goes into the log, and nothing else
 * here reads it.
 */

#include <stdbool.h>
#include <stdint.h>

#include "pd.h"
#include "board.h"
#include "i2c.h"
#include "log.h"
#include "pd_msg.h"

#define PIN_SCL             6               /* PB6 */
#define PIN_SDA             7               /* PB7 */
#define PIN_INT_N           4               /* PB4 */

#define ADDR                0x22u
#define REG_DEVICE_ID       0x01u
#define REG_SWITCHES0       0x02u
#define REG_SWITCHES1       0x03u
#define REG_CONTROL0        0x06u
#define REG_CONTROL1        0x07u
#define REG_CONTROL3        0x09u
#define REG_MASK            0x0Au
#define REG_POWER           0x0Bu
#define REG_RESET           0x0Cu
#define REG_MASKA           0x0Eu
#define REG_MASKB           0x0Fu
#define REG_STATUS0A        0x3Cu           /* the block: Status0a, Status1a, Interrupta, Interruptb, Status0, Status1, Interrupt */
#define REG_STATUS0         0x40u
#define REG_STATUS1         0x41u
#define REG_FIFO            0x43u           /* no address increment: every byte of a transfer is the FIFO's */
#define BLOCK_LEN           7u
#define BLOCK_INTERRUPTA    2u
#define BLOCK_STATUS1       5u
#define BLOCK_INTERRUPT     6u

#define RESET_SW_PD         0x03u           /* SW_RES and PD_RESET: the chip's registers and the PD logic, no message */
#define RESET_PD_RESET      0x02u
#define POWER_ALL           0x0Fu           /* bandgap, receiver and references, measure block, oscillator */
#define CONTROL3_RETRIES    0x07u           /* AUTO_RETRY, N_RETRIES 3; AUTO_SOFTRESET and AUTO_HARDRESET 0 */
#define MASK_OPEN           0xF5u           /* unmasked: I_ALERT, I_COLLISION */
#define MASKA_OPEN          0xE8u           /* unmasked: I_RETRYFAIL, I_TXSENT, I_SOFTRST, I_HARDRST */
#define MASKB_OPEN          0x00u           /* unmasked: I_GCRCSENT, a packet came and its GoodCRC went out */
#define CONTROL0_INT_ON     0x00u           /* INT_MASK 0; the reset value 0x24 masks every interrupt */
#define CONTROL0_TX_FLUSH   0x40u
#define CONTROL1_RX_FLUSH   0x04u
#define SWITCHES0_MEAS_CC1  0x07u           /* PDWN1, PDWN2, MEAS_CC1 */
#define SWITCHES0_MEAS_CC2  0x0Bu           /* PDWN1, PDWN2, MEAS_CC2 */
#define SWITCHES1_CC1       0x25u           /* GoodCRC as revision 2.0, sink, UFP; AUTO_CRC; TXCC1 */
#define SWITCHES1_CC2       0x26u           /* ... TXCC2 */
#define BC_LVL_MASK         0x03u           /* Status0 bits 1:0 */
#define STATUS1_RX_EMPTY    0x20u
#define INTA_HARDRST        0x01u
#define INTA_TXSENT         0x04u
#define INTA_RETRYFAIL      0x10u
#define INT_COLLISION       0x02u
#define TOKEN_SOP_MASK      0xE0u           /* RxFIFO token 111b_bbbb: an SOP packet (Table 42) */
#define TOKEN_SOP           0xE0u

/* The 1 kHz tick: the APB1 timer clock is 96 MHz (heater.c), 96 MHz / (95 + 1) / (999 + 1) = 1 kHz. */
#define RCC_TIM4EN          0x00000004u     /* APB1 clock of TIM4; ch32f20x.h has no name for it */
#define TICK_PSC            95u
#define TICK_ARR            999u
#define TICK_PRIORITY       15u             /* the lowest of the four priority bits of this MCU */

#define RESET_WAIT_MS       50u
#define CC_SETTLE_MS        2u              /* at least 1 ms of the measure block on one CC before BC_LVL is read */
#define CC_RETRY_MS         100u
#define BC_POLL_MS          1000u           /* no PD: the taken CC's BC_LVL read again, a source without PD may change its Rp */
#define WAIT_CAPS_MS        620u            /* tTypeCSinkWaitCap, its longest */
#define SENDER_RESPONSE_MS  30u             /* tSenderResponse, its longest, from the GoodCRC */
#define PS_TRANSITION_MS    550u            /* tPSTransition, its longest */
#define SINK_REQUEST_MS     100u            /* tSinkRequest: the Request again after Wait */
#define TX_TIMEOUT_MS       10u             /* 4 tries of tTransmit 195 us + tReceive 1.1 ms take ~5 ms */
#define TX_SENDS            2u              /* sends of one message stopped by collisions */
#define SAFE_MV             5000u           /* PDO 1 is 5 V fixed by the specification: every source has it */
#define HV_FAILS_MAX        2u

enum state {
    S_OFF,                  /* the chip did not answer: no PD until the reset, the timer not started */
    S_CC,                   /* measuring CC1 and CC2, and while there is no Rp on either */
    S_WAIT_CAPS,
    S_REQUEST,              /* the Request on its way, until I_TXSENT */
    S_WAIT_ACCEPT,
    S_WAIT_PS_RDY,
    S_READY,
    S_SOFT_RESET,           /* our Soft_Reset on its way */
    S_SOFT_RESET_ACCEPT,    /* ... sent, its Accept awaited */
    S_NO_PD,                /* no contract known; late caps and a source's Soft_Reset still taken */
};

enum tx_kind { TX_REQUEST, TX_SOFT_RESET, TX_REPLY };

enum event_code {
    EV_CC,                  /* a: BC_LVL of CC1, b: of CC2, c: the CC taken */
    EV_NO_RP,
    EV_CAPS,                /* a: the revision's major number, b: the PDO count; EV_CAPS_PDOS follow */
    EV_CAPS_PDOS,           /* up to three PDOs, in order */
    EV_REQUEST,             /* a: position << 16 | mV, b: mA, c: ms since the caps */
    EV_ACCEPT,
    EV_REJECT,
    EV_WAIT,
    EV_CONTRACT,            /* a: mV << 16 | mA, b: ms since the Request's GoodCRC, c: the longest service, us */
    EV_NO_CAPS,
    EV_SOFT_RESET_FAILED,   /* c: the longest service, us */
    EV_TIMEOUT,             /* a: 0 Accept, 1 PS_RDY */
    EV_NOT_SENT,            /* the Request got no GoodCRC */
    EV_TX_QUIET,            /* the chip said nothing about the message in flight: INT_N never came, or the chip is lost */
    EV_SOURCE_SOFT_RESET,
    EV_HARD_RESET,
    EV_SINK_CAPS,
    EV_REJECTED,            /* a: the type */
    EV_UNEXPECTED,          /* a: the type, b: 1 for a data message */
    EV_BAD_CRC,
    EV_DUPLICATE,           /* a: the MessageID */
    EV_GOODCRC_ID,          /* a: the GoodCRC's MessageID, b: the one of our last message */
    EV_BC_ZERO,             /* a: the CC taken; without PD its BC_LVL read 0, the search again */
};

#define EVENTS              16u

static const struct i2c_bus bus = { GPIOB, PIN_SCL, PIN_SDA };

static volatile struct event {
    uint8_t code;
    uint32_t a, b, c;
} events[EVENTS];
static volatile uint32_t ev_head;       /* the interrupt's, moved after the entry is written */
static volatile uint32_t ev_tail;       /* pd_poll()'s */
static volatile uint32_t ev_lost;       /* events the full ring could not take */

/* pd_init() and pd_start() write it before the interrupt runs, the interrupt alone after that. */
static volatile uint8_t state = S_OFF;

/*
 * hold is written by the main loop only (pd_hold()); missed by the tick it turned away. The main loop reads and
 * clears missed with interrupts on, which is safe because the tick writes it only while hold is set, and hold is
 * already clear by then: there is no one left to write it.
 */
static volatile bool hold, missed;

/* The interrupt's own. */
static uint32_t now_ms;                 /* board_ms() as the service last read it */
static bool timer_on;
static uint32_t timer_at;
static bool no_rp;                      /* neither CC had an Rp; the search goes on */
static uint8_t cc_step, cc_bc1;
static uint8_t cc_taken;                /* the CC taken, 0 none yet */
static uint8_t tx_id;                   /* the MessageID of our next message */
static int rx_id = -1;                  /* the MessageID last received, -1 none */
static struct {
    bool pending;                       /* sent, no outcome yet */
    uint8_t kind;                       /* enum tx_kind */
    uint16_t header;
    uint32_t obj[PD_SINK_PDOS];
    uint8_t sends;
    uint32_t at;                        /* failed if no outcome by then */
    uint32_t seq;                       /* counts the messages, to tell a collision of this one from one of the last */
} tx;
static uint32_t caps[PD_MAX_PDO];
static unsigned caps_count;
static uint32_t caps_ms;
static unsigned rejected;               /* the position Reject answered since the caps, 0 none */
static struct pd_choice req;            /* the one asked for */
static uint32_t req_ms;                 /* its GoodCRC */
static unsigned contract_pos;           /* 0: no contract known */
static uint32_t contract_mv, contract_ma;
static bool soft_reset_done;            /* our Soft_Reset went out since the last caps */
static uint8_t hv_fails;                /* transitions above 5 V that got no PS_RDY */
static uint32_t longest_us;             /* the longest service since the start */

static void soft_reset_start(void);

static bool reached(uint32_t at)
{
    return (int32_t)(now_ms - at) >= 0;
}

static void clock_update(void)
{
    now_ms = board_ms();
}

/*
 * Microseconds since the start: the millisecond count of SysTick_Handler and the position inside its period, which a
 * service longer than one period would not tell by itself. SysTick_Handler preempts this interrupt, so the two are
 * read until they belong to the same millisecond.
 */
static uint32_t micros(void)
{
    uint32_t ms, val;

    do {
        ms = board_ms();
        val = SysTick->VAL;
    } while (ms != board_ms());
    return ms * 1000u + (SysTick->LOAD + 1u - val) / ((SysTick->LOAD + 1u) / 1000u);
}

/* The state machine's one timer, from now: an I2C transfer before it may have taken milliseconds. */
static void timer(uint32_t ms)
{
    clock_update();
    timer_on = true;
    timer_at = now_ms + ms;
}

static bool wr(uint8_t reg, uint8_t value)
{
    return i2c_write_reg(&bus, ADDR, reg, value);
}

static bool rd(uint8_t reg, uint8_t *buf, unsigned len)
{
    return i2c_read_reg_bytes(&bus, ADDR, reg, buf, len);
}

static void event(uint8_t code, uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t head = ev_head;
    volatile struct event *e;

    if (head - ev_tail >= EVENTS) {
        ev_lost++;
        return;
    }
    e = &events[head % EVENTS];
    e->code = code;
    e->a = a;
    e->b = b;
    e->c = c;
    ev_head = head + 1u;
}

/* The message in tx into the transmit FIFO, after a flush, in one write; a NACK shows as the 10 ms timeout. */
static void tx_write(void)
{
    uint8_t buf[PD_TX_MAX];
    unsigned n = pd_tx_bytes(buf, tx.header, tx.obj);

    tx.sends++;
    (void)wr(REG_CONTROL0, CONTROL0_TX_FLUSH);
    (void)i2c_write_reg_bytes(&bus, ADDR, REG_FIFO, buf, n);
    clock_update();
    tx.pending = true;
    tx.at = now_ms + TX_TIMEOUT_MS;
}

/* A new message with our next MessageID; it replaces one still in flight. */
static void tx_send(uint8_t kind, unsigned type, unsigned ndo, const uint32_t *obj)
{
    tx.kind = kind;
    tx.header = pd_header(type, ndo, tx_id);
    for (unsigned i = 0; i < ndo; i++) {
        tx.obj[i] = obj[i];
    }
    tx.sends = 0;
    tx.seq++;
    tx_write();
}

/* No PD from now on, the contract and the caps not known; the taken CC's BC_LVL is followed from here. */
static void no_pd(void)
{
    state = S_NO_PD;
    caps_count = 0;
    timer_on = false;
    if (cc_taken != 0) {
        timer(BC_POLL_MS);              /* a source without PD: its BC_LVL followed (on_timeout()) */
    }
    contract_pos = 0;
    contract_mv = 0;
    contract_ma = 0;
    event(EV_SOFT_RESET_FAILED, 0, 0, longest_us);
}

/*
 * The message in flight is over: sent (its GoodCRC came) or failed. counted: its MessageID is used up, after I_TXSENT,
 * I_RETRYFAIL or the timeout, not after collisions.
 */
static void tx_over(bool sent, bool counted)
{
    tx.pending = false;
    if (counted) {
        tx_id = (uint8_t)((tx_id + 1u) & 7u);
    }
    if (tx.kind == TX_REQUEST) {
        if (sent) {
            req_ms = now_ms;
            state = S_WAIT_ACCEPT;
            timer(SENDER_RESPONSE_MS);
        } else {
            event(EV_NOT_SENT, 0, 0, 0);
            soft_reset_start();
        }
    } else if (tx.kind == TX_SOFT_RESET) {
        if (sent) {
            state = S_SOFT_RESET_ACCEPT;
            timer(SENDER_RESPONSE_MS);
        } else {
            no_pd();
        }
    }
}

/* The rule on the caps kept, with the voltages above 5 V barred after two failed transitions. */
static void choose(struct pd_choice *c)
{
    pd_choose(caps, caps_count, hv_fails >= HV_FAILS_MAX ? SAFE_MV : PD_MAX_MV, rejected, c);
}

static void request_start(const struct pd_choice *c)
{
    uint32_t rdo = pd_rdo(c->pos, c->ma);

    req.pos = c->pos;
    req.mv = c->mv;
    req.ma = c->ma;
    state = S_REQUEST;
    timer_on = false;
    tx_send(TX_REQUEST, PD_DATA_REQUEST, 1, &rdo);
    /* caps_ms is the tick that found the caps; now_ms is past the Request's write into the FIFO */
    event(EV_REQUEST, (uint32_t)c->pos << 16 | c->mv, c->ma, now_ms - caps_ms);
}

/* In Ready, when the time after Wait has come: the choice again, and a Request if it is not the contract. */
static void ready_check(void)
{
    struct pd_choice c;

    choose(&c);
    if (c.pos != 0 && (c.pos != contract_pos || c.ma != contract_ma)) {
        request_start(&c);
    }
}

/* Our Soft_Reset: the MessageIDs from 0, sent with 0. */
static void soft_reset_start(void)
{
    tx_id = 0;
    rx_id = -1;
    soft_reset_done = true;
    state = S_SOFT_RESET;
    timer_on = false;
    tx_send(TX_SOFT_RESET, PD_CTRL_SOFT_RESET, 0, 0);
}

/* The source's Soft_Reset: the MessageIDs from 0, Accept, the caps awaited; the voltage stays. */
static void source_soft_reset(void)
{
    tx_id = 0;
    rx_id = -1;
    event(EV_SOURCE_SOFT_RESET, 0, 0, 0);
    state = S_WAIT_CAPS;
    timer(WAIT_CAPS_MS);
    tx_send(TX_REPLY, PD_CTRL_ACCEPT, 0, 0);
}

/* Hard Reset signalling received: the PD logic and both FIFOs reset, no contract. VBUS goes to 0 V next. */
static void hard_reset(void)
{
    (void)wr(REG_RESET, RESET_PD_RESET);
    (void)wr(REG_CONTROL0, CONTROL0_TX_FLUSH);
    (void)wr(REG_CONTROL1, CONTROL1_RX_FLUSH);
    tx.pending = false;
    tx_id = 0;
    rx_id = -1;
    soft_reset_done = false;
    contract_pos = 0;
    contract_mv = 0;
    contract_ma = 0;
    event(EV_HARD_RESET, 0, 0, 0);
    state = S_WAIT_CAPS;
    timer(WAIT_CAPS_MS);
}

static void rx_data(uint16_t header, unsigned type, unsigned ndo, const uint32_t *obj)
{
    struct pd_choice c;

    if (type == PD_DATA_SOURCE_CAP && (state == S_WAIT_CAPS || state == S_READY || state == S_NO_PD)) {
        for (unsigned i = 0; i < ndo; i++) {
            caps[i] = obj[i];
        }
        caps_count = ndo;
        caps_ms = now_ms;
        rejected = 0;
        soft_reset_done = false;
        event(EV_CAPS, pd_hdr_rev(header) + 1u, ndo, 0);
        for (unsigned i = 0; i < ndo; i += 3u) {
            event(EV_CAPS_PDOS, caps[i], i + 1u < ndo ? caps[i + 1u] : 0, i + 2u < ndo ? caps[i + 2u] : 0);
        }
        choose(&c);
        request_start(&c);
    } else if (type != PD_DATA_BIST && type != PD_DATA_VENDOR_DEFINED) {
        event(EV_UNEXPECTED, type, 1, 0);
    }
}

static void rx_control(unsigned type)
{
    switch (type) {
    case PD_CTRL_ACCEPT:
        if (state == S_WAIT_ACCEPT) {
            event(EV_ACCEPT, 0, 0, 0);
            state = S_WAIT_PS_RDY;
            timer(PS_TRANSITION_MS);
            return;
        }
        if (state == S_SOFT_RESET_ACCEPT) {
            state = S_WAIT_CAPS;
            timer(WAIT_CAPS_MS);
            return;
        }
        break;
    case PD_CTRL_REJECT:
    case PD_CTRL_WAIT:
        if (state == S_WAIT_ACCEPT) {
            event(type == PD_CTRL_REJECT ? EV_REJECT : EV_WAIT, 0, 0, 0);
            if (contract_pos == 0) {
                state = S_WAIT_CAPS;
                timer(WAIT_CAPS_MS);
            } else if (type == PD_CTRL_REJECT) {
                rejected = req.pos;
                state = S_READY;
                timer_on = false;
            } else {
                state = S_READY;
                timer(SINK_REQUEST_MS);
            }
            return;
        }
        break;
    case PD_CTRL_PS_RDY:
        if (state == S_WAIT_PS_RDY) {
            contract_pos = req.pos;
            contract_mv = req.mv;
            contract_ma = req.ma;
            state = S_READY;
            timer_on = false;
            event(EV_CONTRACT, req.mv << 16 | req.ma, now_ms - req_ms, longest_us);
            return;
        }
        break;
    case PD_CTRL_GET_SINK_CAP:
        if (state == S_READY) {
            tx_send(TX_REPLY, PD_DATA_SINK_CAP, PD_SINK_PDOS, pd_sink_pdos);
            event(EV_SINK_CAPS, 0, 0, 0);
            return;
        }
        break;
    case PD_CTRL_GOTOMIN:
    case PD_CTRL_GET_SOURCE_CAP:
    case PD_CTRL_DR_SWAP:
    case PD_CTRL_PR_SWAP:
    case PD_CTRL_VCONN_SWAP:
        if (state == S_READY) {
            tx_send(TX_REPLY, PD_CTRL_REJECT, 0, 0);
            event(EV_REJECTED, type, 0, 0);
            return;
        }
        break;
    case PD_CTRL_PING:
        return;
    default:
        break;
    }
    event(EV_UNEXPECTED, type, 0, 0);
}

/*
 * One packet out of the receive FIFO: token, header, objects, CRC; read whole whatever it is. false if the I2C failed:
 * the drain stops there, the next service goes on.
 */
static bool rx_packet(void)
{
    uint8_t p[3u + 4u * PD_MAX_PDO + 4u];
    uint32_t obj[PD_MAX_PDO];
    uint16_t header;
    unsigned ndo, type, id;

    if (!rd(REG_FIFO, p, 3)) {
        return false;
    }
    header = (uint16_t)(p[1] | p[2] << 8);
    ndo = pd_hdr_ndo(header);
    if (!rd(REG_FIFO, &p[3], 4u * ndo + 4u)) {
        return false;
    }
    if ((p[0] & TOKEN_SOP_MASK) != TOKEN_SOP) {
        return true;
    }
    if (!pd_crc_ok(&p[1], 2u + 4u * ndo + 4u)) {
        event(EV_BAD_CRC, 0, 0, 0);
        return true;
    }
    if (pd_hdr_extended(header)) {
        return true;
    }
    type = pd_hdr_type(header);
    id = pd_hdr_id(header);
    if (ndo == 0 && type == PD_CTRL_GOODCRC) {
        if (id != pd_hdr_id(tx.header)) {
            event(EV_GOODCRC_ID, id, pd_hdr_id(tx.header), 0);
        }
        return true;
    }
    if (ndo == 0 && type == PD_CTRL_SOFT_RESET) {
        source_soft_reset();
        return true;
    }
    if ((int)id == rx_id) {
        event(EV_DUPLICATE, id, 0, 0);
        return true;
    }
    rx_id = (int)id;
    for (unsigned i = 0; i < ndo; i++) {
        obj[i] = pd_get32(&p[3u + 4u * i]);
    }
    if (ndo != 0) {
        rx_data(header, type, ndo, obj);
    } else {
        rx_control(type);
    }
    return true;
}

/* The CC search, one step per timer: CC1 measured, CC2 measured, the higher BC_LVL from 1 up taken. */
static void cc_step_run(void)
{
    uint8_t status0 = 0;
    uint8_t block[BLOCK_LEN];
    unsigned bc2, cc;

    if (cc_step == 0) {
        (void)wr(REG_SWITCHES0, SWITCHES0_MEAS_CC1);
        cc_step = 1;
        timer(CC_SETTLE_MS);
        return;
    }
    (void)rd(REG_STATUS0, &status0, 1);
    if (cc_step == 1) {
        cc_bc1 = status0 & BC_LVL_MASK;
        (void)wr(REG_SWITCHES0, SWITCHES0_MEAS_CC2);
        cc_step = 2;
        timer(CC_SETTLE_MS);
        return;
    }
    bc2 = status0 & BC_LVL_MASK;
    cc_step = 0;
    if (cc_bc1 == 0 && bc2 == 0) {
        if (!no_rp) {
            event(EV_NO_RP, 0, 0, 0);   /* once while the search goes on */
        }
        no_rp = true;
        timer(CC_RETRY_MS);
        return;
    }
    no_rp = false;
    cc = bc2 > cc_bc1 ? 2u : 1u;
    cc_taken = (uint8_t)cc;
    (void)wr(REG_SWITCHES0, cc == 1u ? SWITCHES0_MEAS_CC1 : SWITCHES0_MEAS_CC2);
    (void)wr(REG_CONTROL0, CONTROL0_TX_FLUSH);
    (void)wr(REG_CONTROL1, CONTROL1_RX_FLUSH);
    (void)wr(REG_RESET, RESET_PD_RESET);
    (void)rd(REG_STATUS0A, block, BLOCK_LEN);   /* the old interrupts cleared */
    /* AUTO_CRC last: a message acknowledged before the flushes and the clear above would be lost unanswered */
    (void)wr(REG_SWITCHES1, cc == 1u ? SWITCHES1_CC1 : SWITCHES1_CC2);
    event(EV_CC, cc_bc1, bc2, cc);
    tx_id = 0;
    rx_id = -1;
    state = S_WAIT_CAPS;
    timer(WAIT_CAPS_MS);
}

/* Everything known of the source forgotten, the CC search from the next tick. */
static void search_again(void)
{
    state = S_CC;
    cc_step = 0;
    cc_taken = 0;
    caps_count = 0;
    rejected = 0;
    req.pos = 0;
    req.mv = req.ma = 0;
    contract_pos = 0;
    contract_mv = 0;
    contract_ma = 0;
    soft_reset_done = false;
    hv_fails = 0;
    no_rp = false;
    tx.pending = false;
    tx_id = 0;
    rx_id = -1;
    timer_on = true;
    timer_at = now_ms;
}

static void on_timeout(void)
{
    timer_on = false;
    switch (state) {
    case S_CC:
        cc_step_run();
        break;
    case S_WAIT_CAPS:
        if (soft_reset_done) {
            no_pd();
        } else {
            event(EV_NO_CAPS, 0, 0, 0);
            soft_reset_start();
        }
        break;
    case S_WAIT_ACCEPT:
        event(EV_TIMEOUT, 0, 0, 0);
        soft_reset_start();
        break;
    case S_WAIT_PS_RDY:
        event(EV_TIMEOUT, 1, 0, 0);
        if (req.mv > SAFE_MV) {
            hv_fails++;
        }
        soft_reset_start();
        break;
    case S_SOFT_RESET_ACCEPT:
        no_pd();
        break;
    case S_READY:
        ready_check();
        break;
    case S_NO_PD: {
        uint8_t status0;

        if (rd(REG_STATUS0, &status0, 1) && (status0 & BC_LVL_MASK) == 0) {
            event(EV_BC_ZERO, cc_taken, 0, 0);
            search_again();             /* no Rp on the taken CC: the plug turned over, or the source gone */
            break;
        }
        timer(BC_POLL_MS);
        break;
    }
    default:
        break;
    }
}

static void service(bool int_low)
{
    uint8_t block[BLOCK_LEN];
    uint32_t seq = tx.seq;

    if (int_low && state != S_CC && rd(REG_STATUS0A, block, BLOCK_LEN)) {
        uint8_t status1 = block[BLOCK_STATUS1];

        if (block[BLOCK_INTERRUPTA] & INTA_HARDRST) {
            hard_reset();
            return;
        }
        if (tx.pending && (block[BLOCK_INTERRUPTA] & (INTA_TXSENT | INTA_RETRYFAIL))) {
            tx_over((block[BLOCK_INTERRUPTA] & INTA_TXSENT) != 0, true);
        }
        while (!(status1 & STATUS1_RX_EMPTY)) {
            if (!rx_packet() || !rd(REG_STATUS1, &status1, 1)) {
                break;
            }
        }
        if ((block[BLOCK_INTERRUPT] & INT_COLLISION) && tx.pending && tx.seq == seq) {
            if (tx.sends < TX_SENDS) {
                tx_write();
            } else {
                tx_over(false, false);
            }
        }
    }
    if (tx.pending && reached(tx.at)) {
        event(EV_TX_QUIET, 0, 0, 0);
        tx_over(false, true);
    }
    if (timer_on && reached(timer_at)) {
        on_timeout();
    }
}

/*
 * The tick turned away while the hold was on is not lost: it runs the moment the hold goes, which is the gap between
 * two 1-Wire bytes, where the line idles high and nothing times it. Holding without that would blind PD for a whole
 * 1-Wire transaction, 19 ms of reading the plate's name once a second, against the 24 ms a strict source gives the
 * sink to answer its capabilities. Pending the interrupt from inside the handler instead would spin it: its line is
 * level triggered.
 */
void pd_hold(bool on)
{
    hold = on;
    if (!on && missed) {
        missed = false;
        NVIC_SetPendingIRQ(TIM4_IRQn);
    }
}

void TIM4_IRQHandler(void)
{
    bool int_low;

    TIM4->INTFR &= (uint16_t)~TIM_UIF;
    if (hold) {
        missed = true;                      /* pd_hold(false) runs this tick at once: see there */
        return;
    }
    clock_update();
    int_low = (GPIOB->INDR & (1u << PIN_INT_N)) == 0;
    if (int_low || (timer_on && reached(timer_at)) || (tx.pending && reached(tx.at))) {
        uint32_t start = micros();
        uint32_t us;

        service(int_low);
        us = micros() - start;
        if (us > longest_us) {
            longest_us = us;
        }
    }
}

/* Point the measure block at one CC line, let it settle and read its BC_LVL; false when the chip stopped answering. */
static bool measure(uint8_t switches0, uint8_t *level)
{
    uint8_t status;

    if (!wr(REG_SWITCHES0, switches0)) {
        return false;
    }
    delay_ms(CC_SETTLE_MS);
    if (!rd(REG_STATUS0, &status, 1)) {
        return false;
    }
    *level = status & BC_LVL_MASK;
    return true;
}

bool pd_init(void)
{
    uint8_t id, cc1, cc2;

    i2c_init(&bus);
    /* PB4 is also JTAG NJTRST, and the GPIO reads it whatever SWJ_CFG says: measured on the plate. */
    gpio_set(GPIOB, PIN_INT_N);         /* the ODR bit picks the direction of the pull: up, INT_N being open drain */
    gpio_cfg(GPIOB, PIN_INT_N, GPIO_IN_PULL);
    if (!rd(REG_DEVICE_ID, &id, 1)) {
        log_printf("pd: no ACK from 0x%02x on PB6/PB7\n", ADDR);
        return false;
    }
    log_printf("pd: device id 0x%02x\n", id);

    if (!wr(REG_RESET, RESET_SW_PD)) {
        log_printf("pd: reset not acknowledged\n");
        return false;
    }
    delay_ms(RESET_WAIT_MS);
    if (!wr(REG_POWER, POWER_ALL) || !measure(SWITCHES0_MEAS_CC1, &cc1)) {
        log_printf("pd: lost the chip after reset\n");
        return false;
    }
    if (!measure(SWITCHES0_MEAS_CC2, &cc2)) {
        log_printf("pd: lost the chip after reset\n");
        return false;
    }
    log_printf("pd: BC_LVL cc1 %u cc2 %u\n", cc1, cc2);

    /* The sink set-up: the interrupts the state machine needs, and INT_N unmasked last. */
    if (!wr(REG_CONTROL3, CONTROL3_RETRIES) || !wr(REG_MASK, MASK_OPEN) || !wr(REG_MASKA, MASKA_OPEN)
        || !wr(REG_MASKB, MASKB_OPEN) || !wr(REG_CONTROL0, CONTROL0_INT_ON)) {
        log_printf("pd: lost the chip while setting it up\n");
        return false;
    }
    state = S_CC;
    return true;
}

void pd_start(void)
{
    if (state == S_OFF) {
        return;
    }
    clock_update();
    timer_on = true;                    /* the first CC step on the first tick */
    timer_at = now_ms;
    RCC->APB1PCENR |= RCC_TIM4EN;
    RCC->APB1PRSTR |= RCC_TIM4RST;
    RCC->APB1PRSTR &= ~RCC_TIM4RST;
    TIM4->PSC = TICK_PSC;
    TIM4->ATRLR = TICK_ARR;
    TIM4->SWEVGR = TIM_UG;              /* the prescaler loaded */
    TIM4->INTFR &= (uint16_t)~TIM_UIF;  /* ... and the update event it made cleared */
    TIM4->DMAINTENR = TIM_UIE;
    TIM4->CTLR1 = TIM_CEN;              /* counts up to ATRLR and over again; no compare output is ever enabled */
    NVIC_ClearPendingIRQ(TIM4_IRQn);
    NVIC_SetPriority(TIM4_IRQn, TICK_PRIORITY);
    NVIC_EnableIRQ(TIM4_IRQn);
}

/* One source PDO of the caps line: fixed ones with their voltage and current, the others by kind. */
static void log_pdo(unsigned pos, uint32_t pdo, bool more)
{
    static const char *const kind[] = { "fixed", "battery", "variable", "pps" };

    if (pd_pdo_kind(pdo) == PD_PDO_FIXED) {
        log_printf(" %u %lumV %lumA%s", pos, pd_pdo_mv(pdo), pd_pdo_ma(pdo), more ? "," : "");
    } else {
        log_printf(" %u %s%s", pos, kind[pd_pdo_kind(pdo)], more ? "," : "");
    }
}

static void log_event(const volatile struct event *e)
{
    static unsigned caps_left, caps_pos;
    uint32_t a = e->a, b = e->b, c = e->c;

    if (caps_left != 0 && e->code != EV_CAPS_PDOS) {
        log_printf(" ...\n");               /* the rest of the caps was lost */
        caps_left = 0;
    }
    switch (e->code) {
    case EV_CC:
        log_printf("pd: cc1 bc_lvl %lu cc2 bc_lvl %lu, cc%lu\n", a, b, c);
        break;
    case EV_NO_RP:
        log_printf("pd: no Rp on CC, searching\n");
        break;
    case EV_BC_ZERO:
        log_printf("pd: cc%lu bc_lvl 0 without PD, searching again\n", a);
        break;
    case EV_CAPS:
        log_printf("pd: caps rev %lu.0:", a);
        caps_left = b;
        caps_pos = 0;
        if (caps_left == 0) {
            log_printf("\n");
        }
        break;
    case EV_CAPS_PDOS: {
        uint32_t pdo[3] = { a, b, c };

        for (unsigned i = 0; i < 3u && caps_left != 0; i++) {
            caps_left--;
            log_pdo(++caps_pos, pdo[i], caps_left != 0);
        }
        if (caps_left == 0) {
            log_printf("\n");
        }
        break;
    }
    case EV_REQUEST:
        log_printf("pd: request %lu %lumV %lumA, %lums after the caps\n", a >> 16, a & 0xFFFFu, b, c);
        break;
    case EV_ACCEPT:
        log_printf("pd: accept\n");
        break;
    case EV_REJECT:
        log_printf("pd: reject\n");
        break;
    case EV_WAIT:
        log_printf("pd: wait\n");
        break;
    case EV_CONTRACT:
        log_printf("pd: contract %lumV %lumA after %lums, longest service %luus\n", a >> 16, a & 0xFFFFu, b, c);
        break;
    case EV_NO_CAPS:
        log_printf("pd: no caps in %u ms, soft reset\n", WAIT_CAPS_MS);
        break;
    case EV_SOFT_RESET_FAILED:
        log_printf("pd: soft reset failed, no PD, longest service %luus\n", c);
        break;
    case EV_TIMEOUT:
        log_printf("pd: %s timeout, soft reset\n", a == 0 ? "accept" : "ps_rdy");
        break;
    case EV_NOT_SENT:
        log_printf("pd: request not sent, soft reset\n");
        break;
    case EV_TX_QUIET:
        log_printf("pd: the chip said nothing about the message in %u ms\n", TX_TIMEOUT_MS);
        break;
    case EV_SOURCE_SOFT_RESET:
        log_printf("pd: source soft reset\n");
        break;
    case EV_HARD_RESET:
        log_printf("pd: hard reset received\n");
        break;
    case EV_SINK_CAPS:
        log_printf("pd: sink caps sent\n");
        break;
    case EV_REJECTED:
        log_printf("pd: rejected type %lu\n", a);
        break;
    case EV_UNEXPECTED:
        if (b != 0) {
            log_printf("pd: unexpected data type %lu\n", a);
        } else {
            log_printf("pd: unexpected type %lu\n", a);
        }
        break;
    case EV_BAD_CRC:
        log_printf("pd: bad crc\n");
        break;
    case EV_DUPLICATE:
        log_printf("pd: duplicate id %lu\n", a);
        break;
    case EV_GOODCRC_ID:
        log_printf("pd: goodcrc id %lu, sent %lu\n", a, b);
        break;
    default:
        break;
    }
}

void pd_poll(void)
{
    static bool priority_logged;
    static uint32_t lost_seen;
    uint32_t lost;

    if (!priority_logged && state != S_OFF) {
        priority_logged = true;
        log_printf("pd: nvic priority tim4 %lu, systick %lu, usb %lu\n", NVIC_GetPriority(TIM4_IRQn),
                   NVIC_GetPriority(SysTick_IRQn), NVIC_GetPriority(USB_LP_CAN1_RX0_IRQn));
    }
    while (ev_tail != ev_head) {
        log_event(&events[ev_tail % EVENTS]);
        ev_tail = ev_tail + 1u;
    }
    lost = ev_lost;
    if (lost != lost_seen) {
        log_printf("pd: %lu events lost\n", lost - lost_seen);
        lost_seen = lost;
    }
}

bool pd_contract(uint32_t *mv, uint32_t *ma)
{
    uint32_t primask;
    bool live;

    /* The tick rewrites state, req and contract_*: read them with it masked, so never half of an update. PRIMASK is
     * saved rather than enabled outright, so that a caller inside an interrupt does not leave with it clear. */
    __asm volatile ("mrs %0, primask\n\tcpsid i" : "=r" (primask) : : "memory");
    live = state == S_READY && contract_pos != 0;
    if (live) {
        *mv = contract_mv;                  /* of the contract: a later Request overwrites req.mv */
        *ma = contract_ma;
    }
    __asm volatile ("msr primask, %0" : : "r" (primask) : "memory");
    return live;
}

unsigned pd_source_caps(uint32_t pdo[PD_MAX_PDO])
{
    uint32_t primask;
    unsigned n;

    __asm volatile ("mrs %0, primask\n\tcpsid i" : "=r" (primask) : : "memory");
    n = caps_count;
    for (unsigned i = 0; i < n; i++) {
        pdo[i] = caps[i];
    }
    __asm volatile ("msr primask, %0" : : "r" (primask) : "memory");
    return n;
}
