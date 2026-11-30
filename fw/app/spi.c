#include "spi.h"
#include "board.h"

#define PIN_DISPLAY_CS      4               /* PA4, held high so the display ignores the bus */
#define PIN_SCK             5               /* PA5 */
#define PIN_MISO            6               /* PA6 */
#define PIN_MOSI            7               /* PA7 */
#define PIN_FLASH_CS        14              /* PB14 */

#define W25Q_READ           0x03u

static uint8_t spi1_xfer(uint8_t out)
{
    while (!(SPI1->STATR & SPI_STATR_TXE)) {
    }
    SPI1->DATAR = out;
    while (!(SPI1->STATR & SPI_STATR_RXNE)) {
    }
    return (uint8_t)SPI1->DATAR;
}

void spi1_init(void)
{
    RCC->APB2PCENR |= RCC_IOPAEN | RCC_IOPBEN | RCC_SPI1EN;
    /* The bootloader drives the display over SPI1 and may leave a received byte or DMA enables behind,
     * which would shift every reply by one byte; the stock app resets SPI1 the same way (0x0801CBD4). */
    RCC->APB2PRSTR |= RCC_SPI1RST;
    RCC->APB2PRSTR &= ~RCC_SPI1RST;

    gpio_set(GPIOA, PIN_DISPLAY_CS);
    gpio_cfg(GPIOA, PIN_DISPLAY_CS, GPIO_OUT_PP);
    gpio_set(GPIOB, PIN_FLASH_CS);
    gpio_cfg(GPIOB, PIN_FLASH_CS, GPIO_OUT_PP);
    gpio_cfg(GPIOA, PIN_SCK, GPIO_AF_PP);
    gpio_cfg(GPIOA, PIN_MISO, GPIO_IN_FLOAT);
    gpio_cfg(GPIOA, PIN_MOSI, GPIO_AF_PP);

    /* 0x030F, as SPI_Init writes it from the stock structure: master, internal NSS, clock high and second edge, /4. */
    SPI1->CTLR1 = SPI_CTLR1_MSTR | SPI_CTLR1_SSI | SPI_CTLR1_SSM | SPI_CTLR1_CPOL | SPI_CTLR1_CPHA | SPI_CTLR1_BR_0;
    SPI1->CTLR1 |= SPI_CTLR1_SPE;
}

void w25q_read(uint32_t address, uint8_t *dst, uint16_t len)
{
    gpio_clear(GPIOB, PIN_FLASH_CS);
    spi1_xfer(W25Q_READ);
    spi1_xfer((uint8_t)(address >> 16));
    spi1_xfer((uint8_t)(address >> 8));
    spi1_xfer((uint8_t)address);
    for (uint16_t i = 0; i < len; i++) {
        dst[i] = spi1_xfer(0xFF);
    }
    gpio_set(GPIOB, PIN_FLASH_CS);
}
