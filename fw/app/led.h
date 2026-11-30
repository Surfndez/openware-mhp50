#ifndef LED_H
#define LED_H

#include <stdint.h>

/*
 * The RGB LED on PB15, a one-wire LED of the WS2812 kind fed from SPI2 MOSI by DMA1 channel 5, as the Miniware loader
 * does it (rgb_led_spi2_init 0x080023F0). The LED is left off. systick_start first: led_set() waits in microseconds.
 */
void led_init(void);

/* Show the colour, 0..255 each; the LED holds it until the next call. Waits for the frame before it to go out. */
void led_set(uint8_t r, uint8_t g, uint8_t b);

#endif
