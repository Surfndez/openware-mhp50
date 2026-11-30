/*
 * The RGB LED as the Miniware loader drives it (rgb_led_timing 0x08002364, rgb_led_spi2_init 0x080023F0, rgb_led_set
 * 0x08002478, rgb_led_dma 0x08002500). SPI2 sends one byte for every bit of the LED's 24-bit colour, MSB first,
 * transmit only on PB15, at 96 MHz / 16 = 6 MHz, so that a byte lasts 1.33 us:
 *   a 0 bit is 0xC0, high for 333 ns,
 *   a 1 bit is 0xF0, high for 667 ns.
 * The loader sends the same pulses at the end of the byte, 0x03 and 0x0F; here they come first, so that a frame ends
 * with the line low. The colour goes out as green, red, blue. The line idles low, which is the LED's reset.
 */

#include "led.h"
#include "board.h"

#define PIN_DIN             15              /* PB15 */

#define RCC_SPI2EN          0x00004000u     /* APB1 clock of SPI2; ch32f20x.h has no name for it */

#define BIT_0               0xC0u
#define BIT_1               0xF0u
#define FRAME_BYTES         24u             /* 3 colours of 8 bits, a byte for each */

/* The LED latches after this long a low line; the data sheets of the WS2812 family ask for 50 to 280 us. */
#define LED_RESET_US        300u

static uint8_t frame[FRAME_BYTES];

static void put_colour(uint8_t *out, uint8_t value)
{
    for (unsigned i = 0; i < 8u; i++) {
        out[i] = (value & (0x80u >> i)) ? BIT_1 : BIT_0;
    }
}

/* The previous frame is out of the DMA and the shifter. */
static void wait_sent(void)
{
    while (DMA1_Channel5->CNTR != 0) {
    }
    while (SPI2->STATR & SPI_STATR_BSY) {
    }
}

void led_init(void)
{
    RCC->APB2PCENR |= RCC_IOPBEN;
    RCC->APB1PCENR |= RCC_SPI2EN;
    RCC->AHBPCENR |= RCC_DMA1EN;
    /* The loader drives the LED through the same SPI2 and DMA and may leave them running. */
    RCC->APB1PRSTR |= RCC_SPI2RST;
    RCC->APB1PRSTR &= ~RCC_SPI2RST;
    DMA1_Channel5->CFGR = 0;

    gpio_cfg(GPIOB, PIN_DIN, GPIO_AF_PP);
    /* One line, transmit only; master with the internal select; clock low when idle, first edge; /16; 8 bits. */
    SPI2->CTLR1 = SPI_CTLR1_BIDIMODE | SPI_CTLR1_BIDIOE | SPI_CTLR1_MSTR | SPI_CTLR1_SSI | SPI_CTLR1_SSM |
                  SPI_CTLR1_BR_1 | SPI_CTLR1_BR_0;
    SPI2->CTLR2 = SPI_CTLR2_TXDMAEN;
    SPI2->CTLR1 |= SPI_CTLR1_SPE;
    led_set(0, 0, 0);
}

void led_set(uint8_t r, uint8_t g, uint8_t b)
{
    wait_sent();
    put_colour(&frame[0], g);
    put_colour(&frame[8], r);
    put_colour(&frame[16], b);
    delay_us(LED_RESET_US);

    DMA1_Channel5->CFGR &= ~DMA_CFGR1_EN;
    DMA1->INTFCR = DMA_CGIF5;
    DMA1_Channel5->PADDR = (uint32_t)&SPI2->DATAR;
    DMA1_Channel5->MADDR = (uint32_t)frame;
    DMA1_Channel5->CNTR = FRAME_BYTES;
    DMA1_Channel5->CFGR = DMA_CFGR1_DIR | DMA_CFGR1_MINC | DMA_CFGR1_PL | DMA_CFGR1_EN;
}
