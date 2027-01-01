/* SPDX-License-Identifier: BSD-3-Clause */
/* Independent 144 MHz system clock setup for the CH32V317 ProbeX application. */
#include "clock_source.h"

uint32_t SystemCoreClock = 144000000U;

void SystemInit(void)
{
    /* Switch safely back to HSI before reconfiguring the PLL. */
    RCC->CTLR |= RCC_HSION;
    RCC->CFGR0 &= 0xF0FF0000U;
    while ((RCC->CFGR0 & RCC_SWS) != 0U) {
    }
    RCC->CTLR &= 0xFEF6FFFFU;
    RCC->CTLR &= 0xFFFBFFFFU;
    RCC->CFGR0 &= 0xFF00FFFFU;
    RCC->CTLR &= 0xEBFFFFFFU;
    RCC->INTR = 0x00FF0000U;
    RCC->CFGR2 = 0x00000000U;

    uint32_t source = select_pll_source();
    RCC->CFGR0 |= RCC_HPRE_DIV1 | RCC_PPRE2_DIV1 | RCC_PPRE1_DIV2;
    RCC->CFGR0 &= ~(RCC_PLLSRC | RCC_PLLXTPRE | RCC_PLLMULL);
    RCC->CFGR0 |= source | RCC_PLLMULL18_EXTEN;

    RCC->CTLR |= RCC_PLLON;
    while (!(RCC->CTLR & RCC_PLLRDY)) {
    }

    RCC->CFGR0 = (RCC->CFGR0 & ~RCC_SW) | RCC_SW_PLL;
    while ((RCC->CFGR0 & RCC_SWS) != 0x08U) {
    }
    SystemCoreClock = 144000000U;
}

void SystemCoreClockUpdate(void)
{
    RCC_ClocksTypeDef clocks;
    RCC_GetClocksFreq(&clocks);
    SystemCoreClock = clocks.SYSCLK_Frequency;
}
