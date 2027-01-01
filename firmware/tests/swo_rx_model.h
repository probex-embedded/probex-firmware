/* SPDX-License-Identifier: BSD-3-Clause
 * Host-side test, real capture commands with deterministic UART and DMA. */
#pragma once
#include "../src/protocol/tunnel_arm.c"
#include <assert.h>
#include <stdio.h>
enum { CDC_UART_RX_DMA_BUFFER_SIZE = 8192, status_success = 0, UART_LCR_DLAB_MASK = 128, TARGET_UART_CLOCK = 1 };
typedef struct {
    unsigned uart_rx_overrun_errors, uart_rx_framing_errors;
} cdc_uart_bridge_stats_t;
static cdc_uart_bridge_stats_t s_stats;
struct cdc_line_coding {
    unsigned dwDTERate, bDataBits;
};
static struct cdc_line_coding s_active_line_coding = {115200, 8};
static struct {
    unsigned LCR, DLL, DLM, OSCR;
} uart;
#define TARGET_UART (&uart)
#define UART_OSCR_OSC_GET(n) (n)
static unsigned uart_root = 80000000;
static int clock_offset;
static unsigned clock_get_frequency(unsigned c)
{
    assert(c == 1);
    return uart_root + clock_offset;
}
static bool s_dtr, s_uart_tx_dma_active, s_uart_rx_loan_length, s_uart_rx_dma_fault;
static bool s_uart_rx_discard_pending, s_session_reset_requested, s_uart_dma_polled;
static bool pin, locked, unstable, tc_pending, halted, jtag, conflict, cdc_dtr;
static probex_board_info_t board;
const probex_board_info_t *probex_board_info(void)
{
    return &board;
}
bool arm_jtag_selected(void)
{
    return jtag;
}
probex_status_t probex_pin_require(unsigned owners)
{
    assert(owners == PROBEX_PIN_SWD);
    return conflict ? PROBER_STATUS_RESOURCE_CONFLICT : PROBER_STATUS_OK;
}
static unsigned s_uart_rx_consumed_bytes, produced, baud, polled;
static uint8_t s_uart_rx_dma_buffer[CDC_UART_RX_DMA_BUFFER_SIZE];
static unsigned uart_lock(void)
{
    assert(!locked);
    locked = true;
    return 1;
}
static void uart_unlock(unsigned v)
{
    assert(locked && v == 1);
    locked = false;
}
static void uart_collect_line_errors(void)
{
}
static void cdc_uart_dma_isr(void)
{
    polled++;
    tc_pending = false;
}
static void uart_rx_dma_rearm(void)
{
    assert(locked && !halted);
}
static void swo_halt_rx_dma(void)
{
    assert(locked);
    halted = true;
}
static int uart_rx_dma_start(void)
{
    assert(locked && halted && !pin);
    halted = s_uart_rx_dma_fault = false;
    produced = s_uart_rx_consumed_bytes = 0;
    return status_success;
}
void cdc_uart_bridge_reset(void);
void probex_board_cdc_set_dtr(bool dtr)
{
    assert(!pin && dtr == s_dtr);
    cdc_dtr = dtr;
}
static int uart_configure(const struct cdc_line_coding *c)
{
    assert(c->bDataBits == 8);
    baud = c->dwDTERate;
    /* Model a different rated root for the non-default CDC setting. */
    uart_root = baud == 1000000 ? 40000000 : 80000000;
    uart.OSCR = baud == 10000000 ? 8 : 10;
    uart.DLL = uart_root / uart.OSCR / baud;
    return 0;
}
bool probex_board_swo_rx(bool enable)
{
    pin = enable;
    return true;
}
static bool uart_rx_produced_bytes(uint32_t *pos)
{
    *pos = produced;
    return !unstable && !tc_pending;
}
#include "../ports/hpm/swo_rx.inc"
