/*
 * The start of the WCH BLE library that ble.c and ble_log.c share, the way the WCH examples start it (EVT/EXAM/BLE,
 * HAL/MCU.c), with these differences:
 *   - the time the library counts comes from its own counter off the 32 MHz crystal (TMOS_TimerInit(NULL)), so
 *     neither the 32 kHz oscillators nor a timer of the board are taken from the firmware; the library does take
 *     the RTC, which this firmware does not use;
 *   - no bonding storage (SNVAddr 0), so no flash callbacks of ours for the library to write it through;
 *   - no sleep, no LED and key tasks, no temperature callback (ADC1 belongs to adc.c);
 *   - an error leaves the radio off and goes into the log instead of hanging in while (1).
 * The library's radio handlers live in the "highcode" input section, which fw/common/image.ld copies into RAM:
 * only the first 128 KB of this chip's flash read without wait states, and the application sits above them.
 */

#include "ble_lib.h"

#include "log.h"

/* The library's own RAM: the 7 KB of the WCH examples and of the stock firmware, and room for the packets of 251
 * bytes the connection of ble.c asks for. */
#define HEAP_SIZE           10240u
#define BUF_NUMBER          5u          /* the examples' default */
/* What TMOS_TimerInit(NULL) sets up itself: 32 MHz / 1024 of the crystal, which is a 50 ppm part. */
#define CLOCK_FREQUENCY     31250u
#define CLOCK_ACCURACY      50u
#define MAC_ADDR            0x1FFFF7E8u /* six bytes of the chip's MAC, as FLASH_GetMACAddress reads them */

#define CALIBRATION_PERIOD_MS   120000u /* BLE_CALIBRATION_PERIOD of the examples; one run takes < 10 ms */
#define CALIBRATION_EVT     0x0001u

static __attribute__((aligned(4))) uint32_t heap[HEAP_SIZE / 4u];
static tmosTaskID lib_task;

/* Seed of the library's random numbers (SYS_GetSysTickCnt of the examples). */
static uint32_t random_seed(void)
{
    return SysTick->VAL;
}

static tmosEvents lib_process_event(tmosTaskID task_id, tmosEvents events)
{
    (void)task_id;
    if (events & SYS_EVENT_MSG) {
        uint8_t *msg = tmos_msg_receive(lib_task);

        if (msg != NULL) {
            tmos_msg_deallocate(msg);
        }
        return events ^ SYS_EVENT_MSG;
    }
    if (events & CALIBRATION_EVT) {
        BLE_RegInit();                  /* the radio against the drift of a plate that warms the board */
        tmos_start_task(lib_task, CALIBRATION_EVT, MS1_TO_SYSTEM_TIME(CALIBRATION_PERIOD_MS));
        return events ^ CALIBRATION_EVT;
    }
    return 0;
}

/*
 * The two interrupts of the library (IRQ 47 and 48, unmasked in the NVIC by ble_lib_start, as the WCH examples do
 * it). They are in RAM with the library's own handlers, for the wait states of the flash above 128 KB; their
 * priority stays where the reset leaves it, 0, which is where the examples leave it and where SysTick runs.
 */
void __attribute__((section("highcode"))) BB_IRQHandler(void)
{
    BB_IRQLibHandler();
}

void __attribute__((section("highcode"))) LLE_IRQHandler(void)
{
    LLE_IRQLibHandler();
}

bool ble_lib_start(uint16_t buf_max_len, uint8_t tx_num_event, uint8_t connect_number)
{
    const volatile uint8_t *mac = (const volatile uint8_t *)MAC_ADDR;
    bleConfig_t cfg;
    uint8_t status;

    if (!tmos_memcmp(VER_LIB, VER_FILE, sizeof(VER_FILE) - 1u)) {
        log_printf("ble: library %s does not match its header %s, Bluetooth off\n",
                   (const char *)VER_LIB, VER_FILE);
        return false;
    }

    /* The 32 MHz crystal's capacitance and current, as the examples and the stock firmware set them. */
    OSC->HSE_CAL_CTRL = (OSC->HSE_CAL_CTRL & ~(0x07u << 28)) | (6u << 28) | (3u << 24);
    RCC->AHBPCENR |= RCC_CRCEN;         /* the library hashes with the CRC unit; module.c clocks it too */

    /* WCHBLE_Init of the examples. Fields left 0: SNVAddr and the flash callbacks (no bonds are stored),
     * idleCB (no sleep), tsCB and rcCB (no ADC and no 32 kHz oscillator to calibrate), staCB. */
    tmos_memset(&cfg, 0, sizeof(cfg));
    cfg.MEMAddr = (uint32_t)heap;       /* the whole RAM of this chip is inside the library's window */
    cfg.MEMLen = sizeof(heap);
    cfg.BufMaxLen = buf_max_len;
    cfg.BufNumber = BUF_NUMBER;
    cfg.TxNumEvent = tx_num_event;
    cfg.TxPower = LL_TX_POWEER_0_DBM;
    cfg.ConnectNumber = connect_number;
    cfg.ClockFrequency = CLOCK_FREQUENCY;
    cfg.ClockAccuracy = CLOCK_ACCURACY;
    cfg.srandCB = random_seed;
    for (unsigned i = 0; i < sizeof(cfg.MacAddr); i++) {
        cfg.MacAddr[i] = mac[i];
    }
    status = BLE_LibInit(&cfg);
    if (status != SUCCESS) {
        log_printf("ble: BLE_LibInit error %u, Bluetooth off\n", (unsigned)status);
        return false;
    }
    status = TMOS_TimerInit(NULL);      /* NULL: the library's own counter off the crystal */
    if (status != SUCCESS) {
        log_printf("ble: TMOS_TimerInit error %u, Bluetooth off\n", (unsigned)status);
        return false;
    }
    NVIC_EnableIRQ(BB_IRQn);
    NVIC_EnableIRQ(LLE_IRQn);
    lib_task = TMOS_ProcessEventRegister(lib_process_event);
    tmos_start_task(lib_task, CALIBRATION_EVT, MS1_TO_SYSTEM_TIME(CALIBRATION_PERIOD_MS));
    log_printf("ble: %s started\n", (const char *)VER_LIB);
    return true;
}
