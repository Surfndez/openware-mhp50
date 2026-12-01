/*
 * Bluetooth of the debug build (make BTLOG=1): the log ring of fw/common/log.c goes out in advertising for a
 * computer that listens (tools/btlog.py, make btlog). The plate has one USB-C socket, so with a USB-PD charger
 * in it there is no USB left to read the log over -- which is the moment the PD exchange needs watching. The
 * plain build has no radio and no vendor binary in it at all, which is why these two calls do nothing there.
 */

#ifndef BLE_LOG_H
#define BLE_LOG_H

#ifdef BTLOG

/*
 * Start the WCH BLE library and the advertising of the log. Call once from main() after the log and USB are up;
 * it does not wait for anything. A library that will not start leaves the radio off and says so in the log.
 */
void ble_log_init(void);

/* Run the library's pending events; call from the main loop. */
void ble_log_poll(void);

#else

static inline void ble_log_init(void)
{
}

static inline void ble_log_poll(void)
{
}

#endif

#endif
