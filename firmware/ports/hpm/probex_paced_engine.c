/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "probex_paced_engine.h"

#include "probex_layout.h"

/* Leave at least 35% of the period for interrupt entry, exit and foreground I/O. */
static bool paced_word_fits(unsigned tick_us, uint32_t cpu_hz, uint32_t word_cycles)
{
    return word_cycles != 0U && (uint64_t)word_cycles * 100000000U <= (uint64_t)cpu_hz * tick_us * 65U;
}

bool probex_paced_ob_word_preempt(uint32_t clock_hz, unsigned period_us, uint32_t cpu_hz, uint32_t word_cycles)
{
    /* Short OB streams defer USB. Run the prepared scan at the timer release
     * instead of waiting for a foreground turn between USB service steps. */
    if (clock_hz == 25000000U)
        return period_us >= 5U && period_us <= 32U && paced_word_fits(period_us, cpu_hz, word_cycles);
    return probex_paced_timer_tick(clock_hz, period_us, 1U, true, false, cpu_hz, word_cycles) != 0U;
}

unsigned probex_paced_window_tick(uint32_t clock_hz, unsigned period_us, unsigned words)
{
    if (words == 0U || words > 4U || period_us % words)
        return 0U;
    const unsigned tick = period_us / words;
    if (clock_hz == 20000000U)
        return tick >= 6U ? tick : 0U;
    return clock_hz == 30000000U && tick >= 5U ? tick : 0U;
}

unsigned probex_paced_timer_tick(uint32_t clock_hz, unsigned period_us, unsigned words,
                                 bool bounded, bool extended_single_word, uint32_t cpu_hz, uint32_t word_cycles)
{
    unsigned tick_us;
    if (clock_hz == 20000000U) {
        tick_us = 6U;
    } else if (clock_hz == 30000000U) {
        tick_us = 5U;
    } else {
        return 0U;
    }
    if (extended_single_word && clock_hz == 30000000U && words == 1U &&
        period_us >= 10U && period_us <= 100U) {
        tick_us = period_us;
    }

    if (!bounded || words == 0U || words > 4U || period_us != words * tick_us ||
        !paced_word_fits(tick_us, cpu_hz, word_cycles)) {
        return 0U;
    }
    return tick_us;
}

void probex_paced_slots_init(probex_paced_slots_t *slots, uint8_t capacity)
{
    slots->capacity = capacity;
    slots->read = 0U;
    slots->write = (uint8_t)probex_paced_next_slot(0U, capacity);
    slots->state[0] = PROBEX_PACED_SLOT_FILLING;
    for (unsigned i = 1U; i < capacity; ++i) {
        slots->state[i] = PROBEX_PACED_SLOT_FREE;
    }
}

PROBER_DEBUG_RAMFUNC
uint8_t probex_paced_slots_reserve(probex_paced_slots_t *slots)
{
    const uint8_t slot = slots->write;
    if (slots->state[slot] != PROBEX_PACED_SLOT_FREE)
        return slots->capacity;
    __atomic_signal_fence(__ATOMIC_ACQUIRE);
    slots->state[slot] = PROBEX_PACED_SLOT_FILLING;
    slots->write = (uint8_t)probex_paced_next_slot(slot, slots->capacity);
    return slot;
}

PROBER_DEBUG_RAMFUNC
uint8_t probex_paced_slots_ready(const probex_paced_slots_t *slots)
{
    const uint8_t slot = slots->read;
    if (slots->state[slot] != PROBEX_PACED_SLOT_READY)
        return slots->capacity;
    __atomic_signal_fence(__ATOMIC_ACQUIRE);
    return slot;
}

PROBER_DEBUG_RAMFUNC
void probex_paced_slots_publish(probex_paced_slots_t *slots, uint8_t slot)
{
    __atomic_signal_fence(__ATOMIC_RELEASE);
    slots->state[slot] = PROBEX_PACED_SLOT_READY;
}

PROBER_DEBUG_RAMFUNC
void probex_paced_slots_release(probex_paced_slots_t *slots, uint8_t slot)
{
    slots->read = (uint8_t)probex_paced_next_slot(slot, slots->capacity);
    __atomic_signal_fence(__ATOMIC_RELEASE);
    slots->state[slot] = PROBEX_PACED_SLOT_FREE;
}
