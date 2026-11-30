/*
 * The two buttons, polled as the stock's button_poll 0x0801B6BC does it with the table at 0x200008C4: a read every
 * 15 ms, a press shorter than 80 ms ignored, a long press at 700 ms. The stock reports a short press on release, and
 * nothing on the release that ends a long one.
 */

#include "buttons.h"
#include "board.h"

#define PIN_A               8               /* PC8 */
#define PIN_B               9               /* PC9 */

#define POLL_MS             15u
#define DEBOUNCE_MS         80u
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
static volatile uint8_t pending;            /* events found by buttons_tick() and not yet taken */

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

/* OR events into pending with interrupts masked: SysTick and the USB interrupt both add to it. */
static void add_pending(uint8_t events)
{
    uint32_t primask;

    __asm volatile ("mrs %0, primask\n\tcpsid i" : "=r" (primask) : : "memory");
    pending |= events;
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
    __disable_irq();
    uint8_t events = pending;
    pending = 0;
    __enable_irq();
    return events;
}
