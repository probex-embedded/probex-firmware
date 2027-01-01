/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once
#include "ch32v30x.h"

/* Both PLL inputs must be 8 MHz to preserve the CPU and UART timings. */
static inline uint32_t select_pll_source(void)
{
    RCC->CTLR |= RCC_HSEON;
    for (uint32_t i = 0; i < HSE_STARTUP_TIMEOUT; ++i) {
        if (RCC->CTLR & RCC_HSERDY)
            return RCC_PLLSRC_HSE | RCC_PLLXTPRE_HSE;
    }
    RCC->CTLR &= ~RCC_HSEON;
    EXTEN->EXTEN_CTR |= EXTEN_PLL_HSI_PRE; /* Bypass the HSI /2 divider. */
    return RCC_PLLSRC_HSI_Div2;
}
