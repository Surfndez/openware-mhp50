/*
 * The CH32F208 registers the firmware's drawing code names, for the browser prototype (tools/proto/proto.c). The
 * stub of make screens already describes every register fw/app/lcd.c and fw/common/board.h touch, so this takes it
 * as it is and only adds what main.c asks for besides: the two interrupt instructions of the core. The real header
 * is vendor/wch/ch32f20x.h.
 */

#include "../screens/ch32f20x.h"

#ifndef PROTO_CH32F20X_H
#define PROTO_CH32F20X_H

/* There is no interrupt in the browser: the page calls the firmware's SysTick handler itself (proto.c). */
static inline void __enable_irq(void)
{
}

static inline void __disable_irq(void)
{
}

#endif
