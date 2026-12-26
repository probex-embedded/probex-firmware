// SPDX-License-Identifier: BSD-3-Clause
#include <assert.h>
#include "../ports/hpm/uart_rx_span.h"

int main(void)
{
    /* USB is stalled, then accepts a short packet. Only those bytes are free. */
    assert(uart_rx_span(4096, 4096, 0) == 0);
    assert(uart_rx_span(4096, 4096, 511) == 511);
    assert(uart_rx_span(4096, 4607, 511) == 0);
    assert(uart_rx_span(4096, 4607, 4607) == 3585);
    /* Both the ring and the byte counter can roll over during long captures. */
    assert(uart_rx_span(4096, UINT32_MAX - 15, UINT32_MAX - 31) == 16);
    assert(uart_rx_span(4096, 0, UINT32_MAX - 31) == 4064);
    assert(uart_rx_span(4096, 0, 0) == 4096);
}
