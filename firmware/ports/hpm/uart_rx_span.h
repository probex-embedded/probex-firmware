// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <stdint.h>

/* Monotonic byte counters wrap at 2^32. The ring size must be a power of two.
 * Never arm DMA across the array boundary or into unread bytes. */
static inline uint32_t uart_rx_span(uint32_t size, uint32_t produced, uint32_t consumed)
{
    const uint32_t available = size - (produced - consumed);
    const uint32_t to_wrap = size - (produced & (size - 1U));
    return available < to_wrap ? available : to_wrap;
}
