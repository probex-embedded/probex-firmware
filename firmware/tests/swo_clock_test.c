/* SPDX-License-Identifier: BSD-3-Clause */
#include "../ports/hpm/hpm_uart_clock.h"
#include <assert.h>
#include <stdio.h>

/* PLL0CLK0..2 and OSC24M on hpm5301evklite. */
static const uint32_t frequencies[] = {720000000, 600000000, 400000000, 24000000};
static clk_src_t source = 3;
static uint32_t divider = 1;

uint32_t get_frequency_for_source(clk_src_t s)
{
    return frequencies[s];
}

clk_src_t clock_get_source(clock_name_t clock)
{
    (void)clock;
    return source;
}

uint32_t clock_get_divider(clock_name_t clock)
{
    (void)clock;
    return divider;
}

hpm_stat_t clock_set_source_divider(clock_name_t clock, clk_src_t s, uint32_t d)
{
    (void)clock;
    assert(d && frequencies[s] <= (uint64_t)d * 80000000);
    source = s;
    divider = d;
    return status_success;
}

hpm_stat_t clock_wait_source_stable(clock_name_t clock)
{
    (void)clock;
    return status_success;
}

int main(void)
{
    const clk_src_t sources[] = {0, 1, 2, 3};
    assert(probex_hpm_select_uart_clock(0, sources, 4, 115200) == status_success);
    const clk_src_t cdc_source = source;
    const uint32_t cdc_divider = divider;
    assert(frequencies[source] <= (uint64_t)divider * PROBEX_UART_CLOCK_MAX_HZ);

    assert(probex_hpm_select_uart_clock(0, sources, 4, 10000000) == status_success);
    assert(frequencies[source] == divider * 80000000U);
    assert(source != cdc_source || divider != cdc_divider);
    assert(probex_hpm_select_uart_clock(0, sources, 4, 20000000) != status_success);
    assert(frequencies[source] == divider * 80000000U);

    assert(probex_hpm_select_uart_clock(0, sources, 4, 115200) == status_success);
    assert(source == cdc_source && divider == cdc_divider);
    puts("PASS SWO 10M at 80 MHz, out-of-range baud rejected, CDC source and divider restored");
}
