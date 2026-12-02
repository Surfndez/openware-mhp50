/*
 * The WCH BLE library (vendor/wch/ble/, wchble.lib V1.4, built by Keil) as both of its users start it: ble.c, the
 * command channel over a connection in the plain build, and ble_log.c, the log broadcast of make BTLOG=1. An image
 * links one of the two, and this start with it.
 */

#ifndef BLE_LIB_H
#define BLE_LIB_H

#include <stdbool.h>
#include <stdint.h>

#include "ch32f20x.h"                   /* first: wchble.h then takes the SUCCESS, TRUE and NULL it misses */

/* The library's header is Keil's: its #pragma anon_unions asks for what C11, and so GCC, does anyway. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#include "wchble.h"
#pragma GCC diagnostic pop

/*
 * Start the library, its timer and its two interrupts, and the calibration of the radio every two minutes; the caller
 * then starts its role. buf_max_len, tx_num_event and connect_number go into the fields of bleConfig_t of those names.
 * False when it would not start: the radio stays off and the log says why.
 */
bool ble_lib_start(uint16_t buf_max_len, uint8_t tx_num_event, uint8_t connect_number);

#endif
