#include "spi.h"
#include "board.h"

#define PIN_SCK             5               /* PA5 */
#define PIN_MISO            6               /* PA6 */
#define PIN_MOSI            7               /* PA7 */
#define PIN_FLASH_CS        14              /* PB14 */

#define W25Q_READ           0x03u
#define W25Q_PAGE_PROGRAM   0x02u
#define W25Q_READ_STATUS1   0x05u
#define W25Q_WRITE_ENABLE   0x06u
#define W25Q_SECTOR_ERASE   0x20u           /* 4 KB */
#define W25Q_STATUS_BUSY    0x01u
#define W25Q_PAGE_SIZE      256u

uint8_t spi1_xfer(uint8_t out)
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

    gpio_set(GPIOA, SPI1_DISPLAY_CS);
    gpio_cfg(GPIOA, SPI1_DISPLAY_CS, GPIO_OUT_PP);
    gpio_set(GPIOB, PIN_FLASH_CS);
    gpio_cfg(GPIOB, PIN_FLASH_CS, GPIO_OUT_PP);
    gpio_cfg(GPIOA, PIN_SCK, GPIO_AF_PP);
    gpio_cfg(GPIOA, PIN_MISO, GPIO_IN_FLOAT);
    gpio_cfg(GPIOA, PIN_MOSI, GPIO_AF_PP);

    /* 0x030F, as SPI_Init writes it from the stock structure: master, internal NSS, clock high and second edge, /4. */
    SPI1->CTLR1 = SPI_CTLR1_MSTR | SPI_CTLR1_SSI | SPI_CTLR1_SSM | SPI_CTLR1_CPOL | SPI_CTLR1_CPHA | SPI_CTLR1_BR_0;
    SPI1->CTLR1 |= SPI_CTLR1_SPE;
}

/* Chip select low, the command and a 24-bit address; the caller moves the data and raises the chip select. */
static void w25q_begin(uint8_t command, uint32_t address)
{
    gpio_clear(GPIOB, PIN_FLASH_CS);
    spi1_xfer(command);
    spi1_xfer((uint8_t)(address >> 16));
    spi1_xfer((uint8_t)(address >> 8));
    spi1_xfer((uint8_t)address);
}

void w25q_read(uint32_t address, uint8_t *dst, uint16_t len)
{
    w25q_begin(W25Q_READ, address);
    for (uint16_t i = 0; i < len; i++) {
        dst[i] = spi1_xfer(0xFF);
    }
    gpio_set(GPIOB, PIN_FLASH_CS);
}

static bool w25q_in_disk(uint32_t address)
{
    return address >= W25Q_DISK_BASE && address < W25Q_DISK_END;
}

static void w25q_write_enable(void)
{
    gpio_clear(GPIOB, PIN_FLASH_CS);
    spi1_xfer(W25Q_WRITE_ENABLE);
    gpio_set(GPIOB, PIN_FLASH_CS);
}

/* Status register 1, read over and over in one transfer until BUSY clears: up to 400 ms for an erase. */
static void w25q_wait_ready(void)
{
    gpio_clear(GPIOB, PIN_FLASH_CS);
    spi1_xfer(W25Q_READ_STATUS1);
    while (spi1_xfer(0xFF) & W25Q_STATUS_BUSY) {
    }
    gpio_set(GPIOB, PIN_FLASH_CS);
}

/* Erase the 4 KB sector that holds address. */
static bool w25q_erase_sector(uint32_t address)
{
    if (!w25q_in_disk(address)) {
        return false;
    }
    w25q_write_enable();
    w25q_begin(W25Q_SECTOR_ERASE, address);
    gpio_set(GPIOB, PIN_FLASH_CS);
    w25q_wait_ready();
    return true;
}

/* Program the 256-byte page at address, a multiple of 256. */
static bool w25q_program_page(uint32_t address, const uint8_t *data)
{
    if (!w25q_in_disk(address)) {
        return false;
    }
    w25q_write_enable();
    w25q_begin(W25Q_PAGE_PROGRAM, address);
    for (unsigned i = 0; i < W25Q_PAGE_SIZE; i++) {
        spi1_xfer(data[i]);
    }
    gpio_set(GPIOB, PIN_FLASH_CS);
    w25q_wait_ready();
    return true;
}

bool w25q_write_block(uint32_t address, const uint8_t *data)
{
    if (!w25q_erase_sector(address)) {
        return false;
    }
    for (unsigned offset = 0; offset < W25Q_BLOCK_SIZE; offset += W25Q_PAGE_SIZE) {
        if (!w25q_program_page(address + offset, data + offset)) {
            return false;
        }
    }
    return true;
}
