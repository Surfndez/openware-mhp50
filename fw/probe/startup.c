/* Vector table and reset sequence. The Miniware bootloader jumps to Reset_Handler of the image at 0x08010000. */

#include <stdint.h>

#include "ch32f20x.h"
#include "probe.h"

#define VECTOR_COUNT        70              /* the CH32F208 table: 16 core entries and 54 interrupts */

extern uint32_t _estack, _sdata, _edata, _sidata, _sbss, _ebss;

extern int main(void);

void Reset_Handler(void);
void __attribute__((noreturn)) reset_main(void);

static void default_handler(void)
{
    for (;;) {
    }
}

static void nmi_handler(void)
{
    for (;;) {
    }
}

static void hard_fault_handler(void)
{
    for (;;) {
    }
}

__attribute__((section(".isr_vector"), used))
const uintptr_t vectors[VECTOR_COUNT] = {
    (uintptr_t)&_estack,
    (uintptr_t)Reset_Handler,
    (uintptr_t)nmi_handler,
    (uintptr_t)hard_fault_handler,
    [4 ... VECTOR_COUNT - 1] = (uintptr_t)default_handler,
};

void __attribute__((used)) reset_main(void)
{
    SCB->VTOR = APP_BASE;
    for (uint32_t *src = &_sidata, *dst = &_sdata; dst < &_edata;) {
        *dst++ = *src++;
    }
    for (uint32_t *dst = &_sbss; dst < &_ebss;) {
        *dst++ = 0;
    }
    SystemInit();
    main();
    for (;;) {
    }
}

/*
 * The bootloader may have left interrupts enabled and its own stack in RAM: mask them and take the stack
 * from the vector table before any C code runs; the probe polls and has no interrupt handlers.
 */
void __attribute__((naked, noreturn)) Reset_Handler(void)
{
    __asm volatile (
        "cpsid i\n"
        "ldr r0, =_estack\n"
        "mov sp, r0\n"
        "bl reset_main\n"
        :
        :
        : "memory");
}
