#include "flash.h"
#include "board.h"
#include "mhp50.h"

#define FLASH_KEY1          0x45670123u
#define FLASH_KEY2          0xCDEF89ABu

#define STATR_ERRORS        (FLASH_STATR_PGERR | FLASH_STATR_WRPRTERR)
/* Set while the page buffer still takes the word last written (SR_WR_BSY of the WCH EVT). */
#define FLASH_STATR_WRBSY   0x02u

/*
 * Erased flash of the CH32F20x reads 0xE339E339, not 0xFFFFFFFF (the note in WCH EVT FLASH_Program; read so on the
 * plate at 0x0804C000). Programmed 0xFF bytes read back as 0xFF.
 */
#define FLASH_ERASED_WORD   0xE339E339u

static bool flash_writable(uint32_t addr, uint32_t len)
{
    return addr >= LOADER_BASE && addr < APP_END && len <= APP_END - addr;
}

/* The controller and its fast mode (needed for the 256-byte erase and the 256-byte page programming) are unlocked for
 * one operation only. */
static void flash_unlock(void)
{
    FLASH->KEYR = FLASH_KEY1;
    FLASH->KEYR = FLASH_KEY2;
    FLASH->MODEKEYR = FLASH_KEY1;
    FLASH->MODEKEYR = FLASH_KEY2;
    FLASH->STATR = FLASH_STATR_EOP | STATR_ERRORS;
}

static void flash_lock(void)
{
    FLASH->CTLR |= FLASH_CTLR_FAST_LOCK;
    FLASH->CTLR |= FLASH_CTLR_LOCK;
}

static void flash_wait(void)
{
    while (FLASH->STATR & FLASH_STATR_BSY) {
    }
}

static void flash_wait_buffer(void)
{
    while (FLASH->STATR & FLASH_STATR_WRBSY) {
    }
}

bool flash_erase_page(uint32_t addr)
{
    const volatile uint32_t *page = (const volatile uint32_t *)addr;
    bool ok;

    if ((addr & (FLASH_PAGE_SIZE - 1u)) != 0 || !flash_writable(addr, FLASH_PAGE_SIZE)) {
        return false;
    }
    iwdg_kick();
    flash_unlock();
    flash_wait();
    FLASH->CTLR |= FLASH_CTLR_PAGE_ER;
    FLASH->ADDR = addr;
    FLASH->CTLR |= FLASH_CTLR_STRT;
    flash_wait();
    FLASH->CTLR &= ~FLASH_CTLR_PAGE_ER;
    ok = (FLASH->STATR & STATR_ERRORS) == 0;
    flash_lock();
    for (uint32_t i = 0; ok && i < FLASH_PAGE_SIZE / 4u; i++) {
        ok = page[i] == FLASH_ERASED_WORD;
    }
    return ok;
}

bool flash_write(uint32_t addr, const uint8_t *data, uint16_t len)
{
    const volatile uint8_t *flash = (const volatile uint8_t *)addr;
    bool ok = true;

    if (len == 0 || (len & 1u) != 0 || (addr & 1u) != 0 || !flash_writable(addr, len)) {
        return false;
    }
    iwdg_kick();
    flash_unlock();
    if (len == FLASH_PAGE_SIZE && (addr & (FLASH_PAGE_SIZE - 1u)) == 0) {
        /* A whole page in one fast programming (FLASH_ProgramPage_Fast of the WCH EVT): its 64 words into the page
         * buffer, then one start; half-word by half-word it takes 128 times about 2 ms. */
        FLASH->CTLR |= FLASH_CTLR_PAGE_PG;
        flash_wait();
        flash_wait_buffer();
        for (uint16_t i = 0; i < len; i += 4) {
            uint32_t word;

            __builtin_memcpy(&word, &data[i], sizeof word);     /* one load, aligned or not (Cortex-M3) */
            *(volatile uint32_t *)(addr + i) = word;
            flash_wait_buffer();
        }
        FLASH->CTLR |= FLASH_CTLR_PG_STRT;
        flash_wait();
        FLASH->CTLR &= ~FLASH_CTLR_PAGE_PG;
        ok = (FLASH->STATR & STATR_ERRORS) == 0;
    } else {
        for (uint16_t i = 0; ok && i < len; i += 2) {
            flash_wait();
            FLASH->CTLR |= FLASH_CTLR_PG;
            *(volatile uint16_t *)(addr + i) = (uint16_t)(data[i] | (data[i + 1] << 8));
            flash_wait();
            FLASH->CTLR &= ~FLASH_CTLR_PG;
            ok = (FLASH->STATR & STATR_ERRORS) == 0;
        }
    }
    flash_lock();
    for (uint16_t i = 0; ok && i < len; i++) {
        ok = flash[i] == data[i];
    }
    return ok;
}
