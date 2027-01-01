/* SPDX-License-Identifier: BSD-3-Clause */
#include "board_config.h"
#include "cdc_uart_bridge.h"
#include "platform.h"
#include "probex_pal.h"
#include "probex_usb.h"

#include <string.h>

#ifndef CH32_CDC_RING_SIZE
#define CH32_CDC_RING_SIZE 8192U
#endif
enum { SIZE = CH32_CDC_RING_SIZE, MASK = SIZE - 1 };
_Static_assert((SIZE & (SIZE - 1U)) == 0U && SIZE > CDC_OUT_BUFFER_SIZE, "CDC ring must be a power of two larger than packet");

#define RX       CDC_DMA_RX
#define TX       CDC_DMA_TX
#define RX_CGIF  CDC_RX_CGIF
#define RX_TCIF  CDC_RX_TCIF
#define RX_CTCIF CDC_RX_CTCIF
#define RX_TEIF  CDC_RX_TEIF
#define TX_CGIF  CDC_TX_CGIF
#define TX_TCIF  CDC_TX_TCIF
#define TX_TEIF  CDC_TX_TEIF

static _Alignas(4) uint8_t rx[SIZE], tx[SIZE], packet[CDC_OUT_BUFFER_SIZE];
static unsigned tx_head, tx_tail, tx_busy;
static unsigned rx_base, rx_tail;
static volatile bool active;
static cdc_uart_bridge_stats_t stats;
static struct cdc_line_coding coding = {115200, 0, 0, 8};

// At high baud, simultaneous UART and SWCLK transitions can corrupt a
// frame on jumper wires. Stop new TX requests, not the DMA channel:
// CNTR and the ring cursor survive. RX remains live throughout.
bool uart_tx_quiet(void)
{
    if (!tx_busy || coding.dwDTERate < 460800)
        return false;
    CDC_USART->CTLR3 &= ~USART_CTLR3_DMAT;
    // At 144 MHz allow up to 50 us for the shift and data registers,
    // then 16.7 us for the trailing response from the target.
    unsigned start = probex_pal_cycles32_now();
    while (!(CDC_USART->STATR & USART_FLAG_TC) && probex_pal_cycles32_now() - start < 7200U) {
    }
    start = probex_pal_cycles32_now();
    while (probex_pal_cycles32_now() - start < 2400U) {
    }
    return true;
}

void uart_tx_resume(void)
{
    CDC_USART->CTLR3 |= USART_CTLR3_DMAT;
}

void cdc_uart_set_enabled(bool enable)
{
    USART_Cmd(CDC_USART, enable ? ENABLE : DISABLE);
}

static void rx_start(void)
{
    RX->CFGR = 0;
    DMA1->INTFCR = RX_CGIF;
    rx_base = rx_tail = 0;
    RX->PADDR = (uintptr_t)&CDC_USART->DATAR;
    RX->MADDR = (uintptr_t)rx;
    RX->CNTR = SIZE;
    RX->CFGR = DMA_CFGR1_MINC | DMA_CFGR1_CIRC | DMA_CFGR1_PL_1 | DMA_CFGR1_EN;
}

// Count complete laps even when the producer catches the consumer exactly.
// Re-sample if the circular DMA reloaded while reading CNTR.
static unsigned rx_position(void)
{
    unsigned left;
    do {
        if (DMA1->INTFR & RX_TCIF) {
            DMA1->INTFCR = RX_CTCIF;
            rx_base += SIZE;
        }
        left = RX->CNTR;
    } while (DMA1->INTFR & RX_TCIF);
    atomic_signal_fence(memory_order_acquire);
    return rx_base + SIZE - left;
}

static void tx_reset(void)
{
    TX->CFGR = 0;
    DMA1->INTFCR = TX_CGIF;
    tx_head = tx_tail = tx_busy = 0;
}

// Called under the USB lock. Keep in-flight bytes reserved until TC.
static void tx_poll(void)
{
    if (tx_busy) {
        unsigned flags = DMA1->INTFR;
        if (!(flags & (TX_TCIF | TX_TEIF)))
            return;
        TX->CFGR = 0;
        DMA1->INTFCR = TX_CGIF;
        if (flags & TX_TEIF)
            stats.dma_tx_errors++;
        stats.usb_to_uart_bytes += tx_busy - TX->CNTR;
        tx_tail = (tx_tail + tx_busy) & MASK;
        tx_busy = 0;
    }
    if (tx_head == tx_tail)
        return;
    tx_busy = (tx_head > tx_tail ? tx_head : SIZE) - tx_tail;
    TX->PADDR = (uintptr_t)&CDC_USART->DATAR;
    TX->MADDR = (uintptr_t)&tx[tx_tail];
    TX->CNTR = tx_busy;
    atomic_signal_fence(memory_order_release);
    TX->CFGR = DMA_CFGR1_DIR | DMA_CFGR1_MINC | DMA_CFGR1_EN;
}

void cdc_uart_bridge_set_line_coding(const struct cdc_line_coding *c)
{
    if (!c || c->dwDTERate < 1200 || c->dwDTERate > 4000000 || c->bDataBits != 8 || c->bParityType > 2 ||
        (c->bCharFormat != 0 && c->bCharFormat != 2)) {
        stats.line_coding_errors++;
        return;
    }
    uint32_t irq = probex_pal_irq_lock();
    coding = *c;
    USART_InitTypeDef cfg;
    USART_StructInit(&cfg);
    cfg.USART_BaudRate = c->dwDTERate;
    cfg.USART_StopBits = c->bCharFormat ? USART_StopBits_2 : USART_StopBits_1;
    if (c->bParityType) {
        cfg.USART_WordLength = USART_WordLength_9b;
        cfg.USART_Parity = c->bParityType == 1 ? USART_Parity_Odd : USART_Parity_Even;
    }
    USART_Cmd(CDC_USART, DISABLE);
    USART_Init(CDC_USART, &cfg);
    tx_reset();
    rx_start();
    CDC_USART->CTLR3 |= USART_CTLR3_DMAR | USART_CTLR3_DMAT;
    USART_Cmd(CDC_USART, ENABLE);
    probex_pal_irq_unlock(irq);
}
void cdc_uart_bridge_init(void)
{
    RCC_AHBPeriphClockCmd(RCC_AHBPeriph_DMA1, ENABLE);
    RCC_APB2PeriphClockCmd(CDC_GPIO_CLK, ENABLE);
    RCC_APB1PeriphClockCmd(CDC_USART_CLK, ENABLE);
    GPIO_InitTypeDef p = {CDC_TX_PIN, GPIO_Speed_2MHz, GPIO_Mode_AF_PP};
    GPIO_Init(CDC_GPIO, &p);
    p.GPIO_Pin = CDC_RX_PIN;
    p.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(CDC_GPIO, &p);
    cdc_uart_bridge_set_line_coding(&coding);
    active = false;
}
void cdc_uart_bridge_get_line_coding(struct cdc_line_coding *out)
{
    *out = coding;
}
void cdc_uart_bridge_set_dtr(bool v)
{
    uint32_t irq = probex_pal_irq_lock();
    if (v != active)
        rx_tail = rx_position();
    active = v;
    probex_pal_irq_unlock(irq);
}
void cdc_uart_bridge_set_rts(bool v) {}
bool cdc_uart_bridge_is_open(void)
{
    return active;
}
void cdc_uart_bridge_get_stats(cdc_uart_bridge_stats_t *out)
{
    uint32_t irq = probex_pal_irq_lock();
    *out = stats;
    probex_pal_irq_unlock(irq);
}
void cdc_uart_bridge_reset(void)
{
    uint32_t irq = probex_pal_irq_lock();
    active = false;
    tx_reset();
    rx_start();
    probex_pal_irq_unlock(irq);
}
bool cdc_uart_bridge_usb_out(const uint8_t *data, size_t n)
{
    uint32_t irq = probex_pal_irq_lock();
    tx_poll();
    if (n > ((tx_tail - tx_head - 1) & MASK)) {
        stats.usb_out_backpressure_events++;
        probex_pal_irq_unlock(irq);
        return false;
    }
    unsigned first = n < SIZE - tx_head ? n : SIZE - tx_head;
    memcpy(tx + tx_head, data, first);
    if (n > first)
        memcpy(tx, data + first, n - first);
    tx_head = (tx_head + n) & MASK;
    tx_poll();
    probex_pal_irq_unlock(irq);
    return true;
}
void cdc_uart_bridge_poll(void (*poll)(bool))
{
    uint32_t irq = probex_pal_irq_lock();
    tx_poll();
    bool space = ((tx_tail - tx_head - 1) & MASK) >= CDC_OUT_BUFFER_SIZE;
    probex_pal_irq_unlock(irq);
    probex_usb_cdc_out_resume(space);
    if (poll)
        poll(false);
    irq = probex_pal_irq_lock();
    unsigned status = CDC_USART->STATR;
    if (status & (USART_FLAG_ORE | USART_FLAG_FE | USART_FLAG_PE)) {
        (void)CDC_USART->DATAR;
        stats.uart_rx_overrun_errors += !!(status & USART_FLAG_ORE);
        stats.uart_rx_framing_errors += !!(status & USART_FLAG_FE);
        stats.uart_rx_parity_errors += !!(status & USART_FLAG_PE);
    }
    if (DMA1->INTFR & RX_TEIF) {
        stats.dma_rx_errors++;
        rx_start();
    }
    unsigned head = rx_position();
    if (!active)
        rx_tail = head;
    if (head - rx_tail > SIZE) {
        stats.uart_rx_dropped_bytes += head - rx_tail - SIZE;
        rx_tail = head - SIZE;
    }
    if (head != rx_tail && probex_usb_cdc_tx_ready()) {
        unsigned pos = rx_tail & MASK, n = head - rx_tail;
        if (n > sizeof packet)
            n = sizeof packet;
        if (n > SIZE - pos)
            n = SIZE - pos;
        memcpy(packet, rx + pos, n);
        if (rx_position() - rx_tail <= SIZE && probex_usb_cdc_submit(packet, n)) {
            rx_tail += n;
            stats.uart_to_usb_bytes += n;
        }
    }
    probex_pal_irq_unlock(irq);
}
