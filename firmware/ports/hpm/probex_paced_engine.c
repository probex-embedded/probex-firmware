/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "probex_paced_engine.h"

#include "probex_layout.h"

enum { paced_work_percent = 65U };

/* Leave at least 35% of the period for interrupt entry, exit and foreground I/O. */
static bool paced_word_fits(unsigned tick_us, uint32_t cpu_hz, uint32_t word_cycles)
{
    return word_cycles != 0U && (uint64_t)word_cycles * 100000000U <= (uint64_t)cpu_hz * tick_us * paced_work_percent;
}

/* A pipelined 41-bit request needs five TAP transitions. Reserve 300 CPU
 * cycles for packing and publishing and 35% of each tick for ISR and I/O. */
static uint32_t word_budget(uint32_t cpu_hz, uint32_t clock_hz, uint32_t idle, bool *bounded)
{
    if (!cpu_hz || !clock_hz || idle > 18U)
        return 0U;
    const uint64_t wire = ((46U + idle) * (uint64_t)cpu_hz + clock_hz - 1U) / clock_hz;
    const uint64_t work = (wire + 300U) * 100000000U;
    const uint64_t budget = (uint64_t)cpu_hz * paced_work_percent;
    const uint64_t minimum = (work + budget - 1U) / budget;
    *bounded = wire * 1000000U <= (uint64_t)cpu_hz * 7U;
    if (!*bounded && minimum <= PROBEX_PACED_SHORT_PERIOD_US)
        return PROBEX_PACED_SHORT_PERIOD_US + 1U;
    return minimum <= 1000000U ? (uint32_t)minimum : 0U;
}

uint32_t probex_board_word_min_us(uint32_t cpu_hz, uint32_t clock_hz, uint32_t idle)
{
    bool bounded;
    return word_budget(cpu_hz, clock_hz, idle, &bounded);
}

probex_word_plan_t probex_paced_word_plan(uint32_t cpu_hz, uint32_t clock_hz,
                                          uint32_t idle, uint32_t period_us)
{
    bool bounded = false;
    const uint32_t minimum = word_budget(cpu_hz, clock_hz, idle, &bounded);
    if (!minimum || period_us < minimum || period_us > 1000000U)
        return PROBEX_WORD_FALLBACK;
    if (!bounded)
        return PROBEX_WORD_FOREGROUND;
    return period_us <= PROBEX_PACED_SHORT_PERIOD_US ? PROBEX_WORD_TIMER : PROBEX_WORD_GUARDED;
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

unsigned probex_paced_apv2_tick(uint32_t clock_hz, unsigned period_us, unsigned words)
{
    if (!clock_hz || !words || words > 4U || period_us % words)
        return 0U;
    /* Standard packet: 46 clocks, eight stop idles, ten clocks of direction
     * and phase allowance, plus 2 us of fixed overhead. Keep the same 35%
     * service reserve as other timer reads. No rounding of group cadence. */
    const unsigned tick = period_us / words;
    /* Also reserve a foreground dispatch and USB service turn per word. */
    if (tick < 20U)
        return 0U;
    const unsigned clocks = PROBEX_PACED_SWD_READ_CLOCKS + PROBEX_PACED_SWD_IDLE_MIN + 10U;
    const uint64_t cost = (uint64_t)clocks * 1000000U + 2ULL * clock_hz;
    return cost * 100U <= (uint64_t)clock_hz * tick * paced_work_percent ? tick : 0U;
}

/* Arm IHI 0031G B4.1.1 p.106 and IHI 0074D B4.1.1 p.114 require at
 * least eight low idle clocks before the host stops SWCLK. B4.2.3 still
 * permits WAIT when the preceding posted AP read is outstanding.
 *
 * Compact reads already drive the first idle. Measure from the first
 * rising edge of the following TX call, excluding software handoff time.
 * The last three edges are the engineering margin suggested by the
 * fixed-duration edge-placement experiment, not a DP pipeline depth.
 * The previous 15-clock TX at 30 MHz placed the first of those three
 * edges 12 periods (400 ns) after the first TX edge. Preserve that span
 * across rates without adding a delay loop or changing any sample point.
 */
unsigned probex_paced_swd_tail(unsigned clock_cycles, unsigned tx_slots, unsigned tick_us,
                               uint32_t cpu_hz, bool apv2)
{
    enum {
        kernel_idle = 1U,
        access_margin_ns = 400U,
        trailing_clocks = 3U,
        previous_long_idle = 16U,
    };
    if (!clock_cycles || !cpu_hz || !tick_us)
        return 0U;

    const uint64_t period = (uint64_t)clock_cycles * 1000000000U;
    const unsigned intervals = (unsigned)(((uint64_t)cpu_hz * access_margin_ns + period - 1U) / period);
    unsigned tail = MAX(PROBEX_PACED_SWD_IDLE_MIN - kernel_idle, intervals + trailing_clocks);

    /* Budget in whole CPU cycles. Division before the percentage keeps
     * even the largest input product inside uint64_t. Leave the IRQ and
     * foreground USB reserve intact for every word in a banked group. */
    const uint64_t budget = (uint64_t)cpu_hz * tick_us / 1000000U * paced_work_percent / 100U;
    const uint64_t fixed = (uint64_t)(PROBEX_PACED_SWD_READ_CLOCKS + kernel_idle) * clock_cycles +
        PROBEX_PACED_SWD_COMPACT_OVERHEAD + PROBEX_PACED_SWD_TAIL_OVERHEAD;
    if (fixed >= budget)
        return 0U;
    const uint64_t available = (budget - fixed) / clock_cycles;

    /* Longer APv2 windows previously sent 16 idles whenever they fit.
     * Keep that coverage until shorter tails are qualified on APv2. */
    if (apv2 && available >= previous_long_idle - kernel_idle)
        tail = MAX(tail, previous_long_idle - kernel_idle);

    /* A truncated tail would defeat the time guarantee. Reject before
     * starting the timer instead of borrowing time from the next word. */
    return tail <= tx_slots && tail <= available ? tail : 0U;
}

bool probex_paced_swd_packet_fits(unsigned period_us, unsigned total, unsigned frame,
                                  unsigned min_frame, uint32_t cpu_hz, uint32_t packet_cycles)
{
    /* The foreground path charges the next deadline for all work following
     * a posted read. Admit a single bounded packet at the requested cadence.
     * A board without a fixed TX/RX pair supplies a zero cycle budget. */
    if (!total || !frame || period_us > PROBEX_PACED_SHORT_PERIOD_US ||
        (frame < min_frame && total > PROBEX_PACED_SLOT_MAX * frame))
        return false;

    return paced_word_fits(period_us, cpu_hz, packet_cycles);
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
