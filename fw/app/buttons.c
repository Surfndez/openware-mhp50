/*
 * The two buttons, polled as the stock's button_poll 0x0801B6BC does it with the table at 0x200008C4: a read every
 * 15 ms and a long press at 700 ms. A short press is reported on release, and the release that ends a long one
 * reports nothing.
 *
 * The stock throws away a press shorter than 80 ms, and a quick tap of a list is exactly that long: it moved
 * nothing. Here a press counts once two consecutive reads have seen it, which is 16 ms at the least and still
 * swallows the bounce of a contact, a few milliseconds at most.
 */

#include "buttons.h"
#include "board.h"

#define PIN_A               8               /* PC8 */
#define PIN_B               9               /* PC9 */

#define POLL_MS             15u
#define DEBOUNCE_MS         POLL_MS     /* seen by two reads in a row */
#define LONG_MS             700u

enum state {
    UP,
    DOWN,                                   /* held, no event yet */
    LONG_SENT,                              /* held, the long event has gone out */
};

struct button {
    unsigned pin;
    uint8_t short_event;
    uint8_t long_event;
    uint8_t state;
    uint32_t down_ms;                       /* when it was first seen pressed */
};

static struct button button[2] = {
    { PIN_A, BUTTON_A_SHORT, BUTTON_A_LONG, UP, 0 },
    { PIN_B, BUTTON_B_SHORT, BUTTON_B_LONG, UP, 0 },
};

static uint32_t next_ms;

/*
 * Events found and not yet taken, oldest first. A queue, not a set: two taps of the same button between two passes
 * of the main loop are two moves of the selection, and an OR of flags would make them one.
 */
#define QUEUE_LEN           8u
static volatile uint8_t queue[QUEUE_LEN];
static volatile uint8_t q_head, q_tail;     /* the next event goes to head; tail is the oldest one left */

void buttons_init(void)
{
    RCC->APB2PCENR |= RCC_IOPCEN;
    for (unsigned i = 0; i < 2u; i++) {
        gpio_cfg(GPIOC, button[i].pin, GPIO_IN_PULL);
        gpio_set(GPIOC, button[i].pin);
    }
}

/* The events the button gives for this read. */
static uint8_t step(struct button *b, uint32_t now_ms)
{
    bool pressed = !(GPIOC->INDR & (1u << b->pin));
    uint32_t held_ms = now_ms - b->down_ms;

    if (pressed) {
        if (b->state == UP) {
            b->state = DOWN;
            b->down_ms = now_ms;
        } else if (b->state == DOWN && held_ms > LONG_MS) {
            b->state = LONG_SENT;
            return b->long_event;
        }
        return 0;
    }
    uint8_t event = (b->state == DOWN && held_ms > DEBOUNCE_MS) ? b->short_event : 0;

    b->state = UP;
    return event;
}

/* Queue the events of a mask, oldest first, with interrupts masked: SysTick and the USB interrupt both add to it.
 * A full queue drops what does not fit, which takes seven presses the main loop never looked at. */
static void add_pending(uint8_t events)
{
    uint32_t primask;

    __asm volatile ("mrs %0, primask\n\tcpsid i" : "=r" (primask) : : "memory");
    for (uint8_t bit = BUTTON_A_SHORT; bit <= BUTTON_B_LONG; bit = (uint8_t)(bit << 1)) {
        uint8_t next = (uint8_t)((q_head + 1u) % QUEUE_LEN);

        if ((events & bit) != 0 && next != q_tail) {
            queue[q_head] = bit;
            q_head = next;
        }
    }
    __asm volatile ("msr primask, %0" : : "r" (primask) : "memory");
}

void buttons_tick(uint32_t now_ms)
{
    uint8_t events = 0;

    if ((int32_t)(now_ms - next_ms) < 0) {
        return;
    }
    next_ms = now_ms + POLL_MS;
    for (unsigned i = 0; i < 2u; i++) {
        events |= step(&button[i], now_ms);
    }
    add_pending(events);
}

void buttons_inject(uint8_t events)
{
    add_pending(events);
}

uint8_t buttons_take(void)
{
    uint8_t event = 0;

    __disable_irq();
    if (q_tail != q_head) {
        event = queue[q_tail];
        q_tail = (uint8_t)((q_tail + 1u) % QUEUE_LEN);
    }
    __enable_irq();
    return event;
}
