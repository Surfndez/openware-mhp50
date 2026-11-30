/*
 * Application for the Miniware MHP50, no heating yet. The loader (fw/loader/) starts it at 0x08012000. It starts the
 * screen, and once a second reads the module in the socket and the sensors and puts them on the screen and into the
 * text log in the noinit RAM ring. It answers the vendor requests of mhp50.h over USB: info, memory reads,
 * reads of the external W25Q64, reset, clearing the fault record. Whatever faults ends in fault.c, which resets into
 * the loader.
 *
 * Over the same USB the host sees the stock disk (msc.c) and writes profile files onto it; the firmware reads the
 * disk only (disk.c): it logs the G-code files at the start and again once the host has stopped writing for a second.
 * USB runs in its interrupt; what needs SPI1 (the W25Q64 reads and writes) waits for the main loop and board_idle().
 *
 * Nothing here drives the heater (PB1, PB13, PD4), the input switches (PC6, PC7), PC0-PC2 or the fan (PA1).
 */

#include "adc.h"
#include "board.h"
#include "disk.h"
#include "fonts.h"
#include "lcd.h"
#include "log.h"
#include "mhp50.h"
#include "module.h"
#include "msc.h"
#include "usb.h"
#include "spi.h"

#define REPORT_PERIOD_MS    1000u
#define DISK_SETTLE_MS      1000u           /* no block written for this long: the host is done, the disk is read again */
#define LINE_LEN            32u             /* a screen line: 26 characters of 6 px fit 160 px */

/* pwr_select_input 0x08016DF8: the stock's input sources */
#define SOURCE_NONE         0u              /* equal codes */
#define SOURCE_DC           1u
#define SOURCE_USB          2u

/* pwr_read_vin_mV 0x08015E00: mV = code * 0x80E80 >> 16, that is 3300 / 4096 * 10 */
#define VIN_SCALE           0x80E80u

static volatile uint32_t ticks_ms;

void SysTick_Handler(void)
{
    ticks_ms++;
}

void USB_LP_CAN1_RX0_IRQHandler(void)
{
    usb_poll();
}

static bool app_in_request(const struct usb_setup *s, uint8_t *reply, uint16_t *len)
{
    uint32_t address = usb_setup_addr(s);

    if (s->bRequest != REQ_SPI_READ || address >= W25Q64_SIZE || s->wLength > W25Q64_SIZE - address) {
        return false;
    }
    w25q_read(address, reply, s->wLength);
    *len = s->wLength;
    return true;
}

static const struct usb_config usb_config = {
    .mode = MODE_APP,
    .in_request = app_in_request,
    .config_descr = msc_config_descr,
    .configured = msc_configured,
    .class_request = msc_class_request,
    .transfer_done = msc_transfer_done,
    .halt_cleared = msc_halt_cleared,
};

static char *put_str(char *p, const char *s)
{
    while (*s != '\0') {
        *p++ = *s++;
    }
    *p = '\0';
    return p;
}

/* v in decimal, right-aligned in width characters. */
static char *put_int(char *p, int32_t v, unsigned width)
{
    char digits[12];
    unsigned n = 0;
    uint32_t u = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;

    do {
        digits[n++] = (char)('0' + u % 10u);
        u /= 10u;
    } while (u != 0);
    if (v < 0) {
        digits[n++] = '-';
    }
    for (; width > n; width--) {
        *p++ = ' ';
    }
    while (n != 0) {
        *p++ = digits[--n];
    }
    *p = '\0';
    return p;
}

/* v in tenths, as "-1.5". */
static char *put_tenths(char *p, int32_t v)
{
    uint32_t u = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;

    if (v < 0) {
        *p++ = '-';
    }
    p = put_int(p, (int32_t)(u / 10u), 0);
    *p++ = '.';
    return put_int(p, (int32_t)(u % 10u), 0);
}

/* The EEPROM name as text: what is not printable ASCII shows as '?'. */
static char *put_name(char *p, const char *name)
{
    for (; *name != '\0'; name++) {
        *p++ = *name >= ' ' && *name <= '~' ? *name : '?';
    }
    *p = '\0';
    return p;
}

/* Read everything once and show it: six lines on the screen, the same six in one log line. */
static void report(void)
{
    static const char *const source_names[] = { [SOURCE_NONE] = "none", [SOURCE_DC] = "DC", [SOURCE_USB] = "USB-C" };
    struct module m;
    char lines[6][LINE_LEN];
    char *p;

    module_detect(&m);

    uint16_t pa2 = adc_read_avg5(ADC_CH_PA2);
    uint16_t pa3 = adc_read_avg5(ADC_CH_PA3);
    uint16_t pc3 = adc_read_avg5(ADC_CH_PC3);
    uint16_t pc5 = adc_read_avg5(ADC_CH_PC5);
    uint16_t pb0 = adc_read_avg5(ADC_CH_PB0);
    int32_t mcu_c = adc_mcu_temp_c();
    int32_t ntc_dc = module_ntc_dc(pa3);
    int32_t plate_dc = module_plate_dc(m.subtype, pc5, ntc_dc);
    unsigned source = pc3 > pa2 ? SOURCE_DC : pa2 > pc3 ? SOURCE_USB : SOURCE_NONE;
    uint32_t vin_mv = (uint32_t)(source == SOURCE_DC ? pc3 : pa2) * VIN_SCALE >> 16;

    if (m.cls == MODULE_PLATE && m.name_valid) {
        p = put_name(put_str(lines[0], "Plate "), m.name);
        put_str(put_int(put_str(p, " ("), m.subtype, 0), ")");
    } else if (m.cls == MODULE_PLATE) {
        put_str(lines[0], "Plate, EEPROM CRC bad");
    } else if (m.cls != MODULE_NONE) {
        put_str(put_str(lines[0], "Adapter "), module_adapter_name(m.cls));
    } else {
        put_str(lines[0], "No module");
    }
    if (m.cls == MODULE_PLATE) {
        p = put_tenths(put_str(lines[1], "Plate "), plate_dc);
        put_str(put_tenths(put_str(p, "C NTC "), ntc_dc), "C");
    } else {
        put_str(lines[1], "Plate -  NTC -");     /* PA3 is the adapter's id voltage, not an NTC */
    }
    p = put_int(put_str(lines[2], "VIN "), (int32_t)vin_mv, 0);
    put_str(put_str(p, "mV "), source_names[source]);
    put_str(put_int(put_str(lines[3], "MCU "), mcu_c, 0), "C");
    p = put_int(put_str(lines[4], "PA2 "), pa2, 4);
    p = put_int(put_str(p, " PA3 "), pa3, 4);
    put_int(put_str(p, " PC3 "), pc3, 4);
    p = put_int(put_str(lines[5], "PC5 "), pc5, 4);
    put_int(put_str(p, " PB0 "), pb0, 4);

    for (unsigned i = 0; i < 6u; i++) {
        lcd_text_line(i * 12u, &font_ter12b, lines[i], i == 0 ? LCD_YELLOW : i >= 4u ? LCD_CYAN : LCD_WHITE, LCD_BLACK);
    }
    log_printf("%lu s: %s | %s | %s | %s | %s %s\n", ticks_ms / 1000u,
               lines[0], lines[1], lines[2], lines[3], lines[4], lines[5]);
}

/* The waits of the display and module drivers do the USB work that needs SPI1: the display is between transfers. */
void board_idle(void)
{
    usb_work();
    msc_work();
}

int main(void)
{
    uint32_t next_report_ms = REPORT_PERIOD_MS;
    uint32_t blocks_seen = 0, last_write_ms = 0;
    bool rescan = false;

    iwdg_kick();
    systick_start(true);
    __enable_irq();
    log_init();
    log_printf("start: build %lu\n", (unsigned long)vectors[VECTOR_ID_WORD]);
    spi1_init();
    lcd_init();
    adc_init();
    module_init();
    log_printf("init: panel rev %u, adc offset %d\n", lcd_panel_rev(), adc_offset());
    disk_scan();
    iwdg_kick();
    usb_init(&usb_config);
    usb_irq_enable();
    for (;;) {
        iwdg_kick();
        usb_work();
        msc_work();
        if (msc_blocks_written() != blocks_seen) {
            blocks_seen = msc_blocks_written();
            last_write_ms = ticks_ms;
            rescan = true;
        }
        if (rescan && ticks_ms - last_write_ms >= DISK_SETTLE_MS) {
            rescan = false;
            disk_scan();
        }
        if ((int32_t)(ticks_ms - next_report_ms) >= 0) {
            report();
            next_report_ms += REPORT_PERIOD_MS;
        }
    }
}
