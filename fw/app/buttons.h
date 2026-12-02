#ifndef BUTTONS_H
#define BUTTONS_H

#include <stdint.h>

/* The events of the two buttons; buttons_take() reports one of them at a time, buttons_inject() takes an OR. */
#define BUTTON_A_SHORT      0x01u
#define BUTTON_A_LONG       0x02u
#define BUTTON_B_SHORT      0x04u
#define BUTTON_B_LONG       0x08u

/* Buttons A on PC8 and B on PC9: inputs with a pull-up, pressed = 0, as the stock's button_init 0x0801B664 sets them. */
void buttons_init(void);

/*
 * Call it from SysTick_Handler with the time in ms, as the stock calls buttons_poll_all 0x0801B7E4, so that a press is
 * seen while the main loop waits on the screen or the module. It reads the buttons every 15 ms and queues the events
 * for buttons_take(). A press gives one event: a long one once the button has been held for 700 ms, while it is still
 * held, or else a short one when it is released. A press that only one read saw is a bounce and gives none.
 */
void buttons_tick(uint32_t now_ms);

/* The oldest event not taken yet, one BUTTON_*, or 0 when there is none; from the main loop. */
uint8_t buttons_take(void);

/* Add events (an OR of BUTTON_*) as if the buttons had given them, for SYSTem:KEY of the command channel (scpi.c). */
void buttons_inject(uint8_t events);

#endif
