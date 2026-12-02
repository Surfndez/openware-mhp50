/*
 * Vector table and reset sequence of both images. The Miniware bootloader jumps to Reset_Handler of the image
 * at 0x08010000 with its own SysTick still running and its VTOR (0x08000000) still set.
 */

#include <stdint.h>

#include "ch32f20x.h"
#include "mhp50.h"

/*
 * The CH32F208 table: 16 core entries and 54 interrupts. The loader takes no interrupt (they stay masked from
 * Reset_Handler on), so its table ends with the core entries: the Makefile gives it VECTOR_COUNT 16.
 */
#ifndef VECTOR_COUNT
#define VECTOR_COUNT        70
#endif
#define CORE_VECTORS        16

extern uint32_t _estack, _sdata, _edata, _sidata, _sbss, _ebss;

extern int main(void);

void Reset_Handler(void);
void __attribute__((noreturn)) reset_main(void);
void SysTick_Handler(void);                 /* image.ld: the default handler unless the image defines its own */
void USB_LP_CAN1_RX0_IRQHandler(void);      /* the same */
void TIM4_IRQHandler(void);                 /* the same; the application's USB PD tick (fw/app/pd.c) */
void BB_IRQHandler(void);                   /* the same; the application's radio (fw/app/ble_lib.c) */
void LLE_IRQHandler(void);                  /* the same */

/* The loader has no handler, so a stray exception ends in the watchdog; the application's fault.c replaces this. */
void __attribute__((weak)) Default_Handler(void)
{
    for (;;) {
    }
}

__attribute__((section(".isr_vector"), used))
const uintptr_t vectors[VECTOR_COUNT] = {
    (uintptr_t)&_estack,
    (uintptr_t)Reset_Handler,
    [2 ... 6] = (uintptr_t)Default_Handler,
    [VECTOR_MAGIC_WORD] = IMAGE_MAGIC,
    [VECTOR_ID_WORD] = IMAGE_ID,
    [9 ... 14] = (uintptr_t)Default_Handler,
    [15] = (uintptr_t)SysTick_Handler,
#if VECTOR_COUNT > CORE_VECTORS
    [16 ... 16 + USB_LP_CAN1_RX0_IRQn - 1] = (uintptr_t)Default_Handler,
    [16 + USB_LP_CAN1_RX0_IRQn] = (uintptr_t)USB_LP_CAN1_RX0_IRQHandler,
    [16 + USB_LP_CAN1_RX0_IRQn + 1 ... 16 + TIM4_IRQn - 1] = (uintptr_t)Default_Handler,
    [16 + TIM4_IRQn] = (uintptr_t)TIM4_IRQHandler,
    [16 + TIM4_IRQn + 1 ... 16 + BB_IRQn - 1] = (uintptr_t)Default_Handler,
    [16 + BB_IRQn] = (uintptr_t)BB_IRQHandler,
    [16 + LLE_IRQn] = (uintptr_t)LLE_IRQHandler,
    [16 + LLE_IRQn + 1 ... VECTOR_COUNT - 1] = (uintptr_t)Default_Handler,
#endif
};

void __attribute__((used)) reset_main(void)
{
    SysTick->CTRL = 0;
    SCB->VTOR = (uint32_t)vectors;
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
 * The bootloader leaves interrupts enabled and its stack in RAM: mask them and take the stack from the
 * vector table before any C code runs; reset_main then stops SysTick and moves the vector table.
 */
void __attribute__((naked, noreturn)) Reset_Handler(void)
{
    __asm volatile (
        "cpsid i\n"
        "movw r0, #:lower16:_estack\n"         /* no literal pool: in one LTO section it would be out of reach */
        "movt r0, #:upper16:_estack\n"
        "mov sp, r0\n"
        "bl reset_main\n"
        :
        :
        : "memory");
}
