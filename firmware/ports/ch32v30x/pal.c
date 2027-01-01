/* SPDX-License-Identifier: BSD-3-Clause */
#include "probex_pal.h"
void probex_pal_delay_us(uint32_t us)
{
    uint64_t start = probex_pal_cycles_now();
    while (probex_pal_cycles_now() - start < (uint64_t)us * (SystemCoreClock / 1000000)) {
    }
}
uint32_t probex_pal_cycles_hz(void)
{
    return SystemCoreClock;
}
uint64_t probex_pal_timer_ticks(void)
{
    return probex_pal_cycles_now();
}
uint32_t probex_pal_timer_hz(void)
{
    return SystemCoreClock;
}
uint32_t probex_pal_take_reset_flags(void)
{
    uint32_t v = 0;
    if (RCC_GetFlagStatus(RCC_FLAG_PORRST))
        v |= PROBEX_RESET_REASON_POWER_ON;
    if (RCC_GetFlagStatus(RCC_FLAG_PINRST))
        v |= PROBEX_RESET_REASON_PIN;
    if (RCC_GetFlagStatus(RCC_FLAG_SFTRST))
        v |= PROBEX_RESET_REASON_SOFTWARE;
    if (RCC_GetFlagStatus(RCC_FLAG_IWDGRST))
        v |= PROBEX_RESET_REASON_WATCHDOG;
    RCC_ClearFlag();
    return v;
}
size_t probex_pal_read_uid_words(uint32_t *p, size_t n)
{
    if (!p)
        return 0;
    if (n > 3)
        n = 3;
    for (unsigned i = 0; i < n; i++)
        p[i] = ((volatile uint32_t *)0x1ffff7e8)[i];
    return n;
}
void probex_pal_watchdog_start(void)
{
    IWDG_WriteAccessCmd(IWDG_WriteAccess_Enable);
    IWDG_SetPrescaler(IWDG_Prescaler_256);
    IWDG_SetReload(4095);
    IWDG_ReloadCounter();
    IWDG_Enable();
}
void probex_pal_watchdog_kick(void)
{
    IWDG_ReloadCounter();
}
void probex_pal_usb_hw_init(uint8_t bus, uintptr_t *base)
{
    *base = USBHS_BASE;
}
bool probex_pal_fault_read(uint32_t *cause, uint32_t *pc, uint32_t *value, bool clear)
{
    return false;
}
void probex_pal_fault_write(uint32_t cause, uint32_t pc, uint32_t value) {}
_Noreturn void probex_pal_fatal_reset(uint32_t cause, uint32_t pc, uint32_t value)
{
    NVIC_SystemReset();
    for (;;) {
    }
}
