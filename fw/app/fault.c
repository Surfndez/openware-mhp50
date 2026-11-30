/*
 * Fault handler of the application. startup.c points every vector except Reset and SysTick at
 * Default_Handler, which it defines weak; this definition replaces it, so HardFault, NMI and every
 * IRQ the application does not handle end up here: the exception state goes to noinit.fault and the
 * chip resets into the loader, where tools/mhp50.py fault reads it.
 */

#include <stdint.h>

#include "board.h"
#include "log.h"
#include "mhp50.h"

#define XPSR_ALIGN_PAD  (1u << 9)   /* the hardware inserted a word to align the frame to 8 bytes */

#define PIN_HEATER_PWM      1       /* PB1, TIM3_CH4 (heater.c) */
#define PIN_HEATER_ENABLE   13      /* PB13 */

/* The frame is r0-r3, r12, lr, pc, xpsr; called from Default_Handler below, still in handler mode. */
void fault_record_and_reset(const uint32_t *frame) __attribute__((noreturn, used));

void fault_record_and_reset(const uint32_t *frame)
{
    uint32_t ipsr;
    volatile struct fault_record *fault = &noinit.fault;

    /* The heater off first, with plain register writes: a fault further on must not leave the PWM running until the
     * watchdog. CCR4 = 0, PB1 a push-pull output at 0, PB13 = 0. */
    TIM3->CH4CVR = 0;
    GPIOB->BCR = 1u << PIN_HEATER_PWM;
    GPIOB->CFGLR = (GPIOB->CFGLR & ~(0xFu << (4u * PIN_HEATER_PWM))) | (GPIO_OUT_PP << (4u * PIN_HEATER_PWM));
    GPIOB->BCR = 1u << PIN_HEATER_ENABLE;

    __asm__ volatile("mrs %0, ipsr" : "=r"(ipsr));
    fault->image_id = (uint32_t)vectors[VECTOR_ID_WORD];
    fault->ipsr = ipsr & 0x1FFu;
    fault->r0 = frame[0];
    fault->r1 = frame[1];
    fault->r2 = frame[2];
    fault->r3 = frame[3];
    fault->r12 = frame[4];
    fault->lr = frame[5];
    fault->pc = frame[6];
    fault->xpsr = frame[7];
    fault->sp = (uint32_t)frame + 32u + ((frame[7] & XPSR_ALIGN_PAD) ? 4u : 0u);
    fault->magic = FAULT_MAGIC;

    log_printf("fault: exc %lu pc 0x%08lx lr 0x%08lx\n", fault->ipsr, fault->pc, fault->lr);
    board_reset(true);
}

/*
 * Pick the stack the frame is on (bit 2 of EXC_RETURN in lr set = process stack) and call C. Basic asm
 * only: naked functions allow no operands.
 */
__attribute__((naked)) void Default_Handler(void)
{
    __asm__ volatile(
        "tst    lr, #4          \n"
        "ite    eq              \n"
        "mrseq  r0, msp         \n"
        "mrsne  r0, psp         \n"
        "b      fault_record_and_reset \n");
}
