/*
 * The plate's Bluetooth. Two files give it, and an image links exactly one of them (Makefile):
 *   ble.c      the plain build: the command channel of scpi.h over the Nordic UART Service, with a connection;
 *   ble_log.c  the debug build, make BTLOG=1: the log ring of fw/common/log.c in advertising for a computer that
 *              listens (tools/btlog.py, make btlog), no connection. The plate has one USB-C socket, so with a
 *              USB-PD charger in it there is no USB left to read the log over -- which is the moment the PD exchange
 *              needs watching.
 */

#ifndef BLE_H
#define BLE_H

/* Start the library and the advertising. Call once from main() after the log and USB are up; it does not wait for
 * anything. A library that will not start leaves the radio off and says so in the log. */
void ble_init(void);

/* Run the library's pending events, and hand what waits to the air; call from the main loop, each pass. */
void ble_poll(void);

#endif
