/*
 * The CH32F208 registers fw/app/lcd.c and fw/common/board.h name, as plain memory, so that make screens can build
 * the firmware's drawing code for this computer (tools/screens/screens.c). Only what those two files touch is here,
 * and only lcd_init() ever writes it; the drawing code does not. The real header is vendor/wch/ch32f20x.h.
 */

#ifndef CH32F20X_H
#define CH32F20X_H

#include <stdint.h>

typedef struct {
    volatile uint32_t CFGLR, CFGHR, INDR, OUTDR, BSHR, BCR, LCKR;
} GPIO_TypeDef;

typedef struct {
    volatile uint32_t CTLR1, CTLR2, SMCFGR, DMAINTENR, INTFR, SWEVGR, CHCTLR1, CHCTLR2,
                      CCER, CNT, PSC, ATRLR, RPTCR, CH1CVR, CH2CVR, CH3CVR, CH4CVR, BDTR, DMACFGR, DMAADR;
} TIM_TypeDef;

typedef struct {
    volatile uint32_t CTLR, CFGR0, INTR, APB2PRSTR, APB1PRSTR, AHBPCENR, APB2PCENR, APB1PCENR;
} RCC_TypeDef;

typedef struct {
    volatile uint32_t CTLR, PSCR, RLDR, STATR;
} IWDG_TypeDef;

extern GPIO_TypeDef *const GPIOA;
extern GPIO_TypeDef *const GPIOB;
extern GPIO_TypeDef *const GPIOD;
extern TIM_TypeDef *const TIM1;
extern RCC_TypeDef *const RCC;
extern IWDG_TypeDef *const IWDG;

#define RCC_IOPAEN          (1u << 2)
#define RCC_IOPBEN          (1u << 3)
#define RCC_IOPDEN          (1u << 5)
#define RCC_TIM1EN          (1u << 11)
#define RCC_TIM1RST         (1u << 11)

#define TIM_CEN             (1u << 0)
#define TIM_UG              (1u << 0)
#define TIM_ARPE            (1u << 7)
#define TIM_CC1E            (1u << 0)
#define TIM_MOE             (1u << 15)
#define TIM_OC1M_1          (1u << 5)
#define TIM_OC1M_2          (1u << 6)

#endif
