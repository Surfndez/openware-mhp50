#ifndef USB_H
#define USB_H

/* Disconnect from the bus, start the USB device peripheral and connect with full speed. */
void usb_init(void);

/* One pass over the peripheral's flags: bus reset and the control transfers of EP0; call it from the main loop. */
void usb_poll(void);

#endif
