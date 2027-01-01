/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once
#include <stdint.h>
#include <stdatomic.h>
#include "ch32v30x.h"
static inline uint32_t probex_pal_irq_lock(void)
{
    // SDK main runs in U mode. Mask USB only. USART2 uses polled DMA.
    uint32_t state = NVIC_GetStatusIRQ(USBHS_IRQn);
    NVIC_DisableIRQ(USBHS_IRQn);
    atomic_signal_fence(memory_order_seq_cst);
    return state;
}
static inline void probex_pal_irq_unlock(uint32_t state)
{
    atomic_signal_fence(memory_order_seq_cst);
    if (state & 1)
        NVIC_EnableIRQ(USBHS_IRQn);
}
static inline uint32_t probex_pal_cycles32_now(void)
{
    return (uint32_t)SysTick->CNT;
}
static inline uint64_t probex_pal_cycles_now(void)
{
    uint64_t a, b;
    do {
        a = SysTick->CNT;
        b = SysTick->CNT;
    } while ((a >> 32) != (b >> 32));
    return b;
}
