/* SPDX-License-Identifier: BSD-3-Clause */
#include "cdc_uart_bridge.h"
#include "platform.h"
#include "probex_usb.h"
#include "probex_pal.h"

enum { MASK = 2047 };
struct ring {
    uint8_t data[MASK + 1];
    volatile unsigned head, tail;
};
static struct ring rx, tx;
static volatile bool active;
static cdc_uart_bridge_stats_t stats;
static struct cdc_line_coding coding = {115200, 0, 0, 8};
static _Alignas(4) uint8_t packet[64];

void USART2_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void USART2_IRQHandler(void)
{
    service_uart();
}
void service_uart(void)
{
    uint32_t s = USART2->STATR;
    if (s & (USART_FLAG_RXNE | USART_FLAG_ORE)) {
        uint8_t v = USART2->DATAR;
        if (s & USART_FLAG_ORE)
            stats.uart_rx_overrun_errors++;
        if (s & USART_FLAG_FE)
            stats.uart_rx_framing_errors++;
        if (s & USART_FLAG_PE)
            stats.uart_rx_parity_errors++;
        unsigned next = (rx.head + 1) & MASK;
        if (next == rx.tail)
            stats.uart_rx_dropped_bytes++;
        else if (active) {
            rx.data[rx.head] = v;
            rx.head = next;
        }
    }
    if ((s & USART_FLAG_TXE) && (USART2->CTLR1 & USART_CTLR1_TXEIE)) {
        if (tx.head == tx.tail)
            USART_ITConfig(USART2, USART_IT_TXE, DISABLE);
        else {
            USART2->DATAR = tx.data[tx.tail];
            tx.tail = (tx.tail + 1) & MASK;
            stats.usb_to_uart_bytes++;
        }
    }
}
void cdc_uart_bridge_set_line_coding(const struct cdc_line_coding *c)
{
    if (!c || c->dwDTERate < 1200 || c->dwDTERate > 1000000 || c->bDataBits != 8 || c->bParityType > 2 ||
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
    USART_Cmd(USART2, DISABLE);
    USART_Init(USART2, &cfg);
    USART_ITConfig(USART2, USART_IT_RXNE, ENABLE);
    USART_Cmd(USART2, ENABLE);
    active = true;
    probex_pal_irq_unlock(irq);
}
void cdc_uart_bridge_init(void)
{
    RCC_APB1PeriphClockCmd(RCC_APB1Periph_USART2, ENABLE);
    GPIO_InitTypeDef p = {GPIO_Pin_2, GPIO_Speed_2MHz, GPIO_Mode_AF_PP};
    GPIO_Init(GPIOA, &p);
    p.GPIO_Pin = GPIO_Pin_3;
    p.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(GPIOA, &p);
    cdc_uart_bridge_set_line_coding(&coding);
    active = false;
    NVIC_EnableIRQ(USART2_IRQn);
}
void cdc_uart_bridge_get_line_coding(struct cdc_line_coding *out)
{
    *out = coding;
}
void cdc_uart_bridge_set_dtr(bool v)
{
    active = v;
    if (!v)
        rx.tail = rx.head;
}
void cdc_uart_bridge_set_rts(bool v) {}
bool cdc_uart_bridge_is_open(void)
{
    return active;
}
void cdc_uart_bridge_get_stats(cdc_uart_bridge_stats_t *out)
{
    *out = stats;
}
void cdc_uart_bridge_reset(void)
{
    uint32_t irq = probex_pal_irq_lock();
    active = false;
    tx.tail = tx.head;
    rx.tail = rx.head;
    probex_pal_irq_unlock(irq);
}
bool cdc_uart_bridge_usb_out(const uint8_t *data, size_t n)
{
    uint32_t irq = probex_pal_irq_lock();
    if (n > ((tx.tail - tx.head - 1) & MASK)) {
        stats.usb_out_backpressure_events++;
        probex_pal_irq_unlock(irq);
        return false;
    }
    while (n--) {
        tx.data[tx.head] = *data++;
        tx.head = (tx.head + 1) & MASK;
    }
    USART_ITConfig(USART2, USART_IT_TXE, ENABLE);
    probex_pal_irq_unlock(irq);
    return true;
}
void cdc_uart_bridge_poll(void (*poll)(bool))
{
    probex_usb_cdc_out_resume(((tx.tail - tx.head - 1) & MASK) >= 64);
    if (poll)
        poll(false);
    uint32_t irq = probex_pal_irq_lock();
    if (rx.head != rx.tail && probex_usb_cdc_tx_ready()) {
        unsigned n = 0, pos = rx.tail;
        while (n < sizeof packet && pos != rx.head) {
            packet[n++] = rx.data[pos];
            pos = (pos + 1) & MASK;
        }
        if (probex_usb_cdc_submit(packet, n)) {
            rx.tail = pos;
            stats.uart_to_usb_bytes += n;
        }
    }
    probex_pal_irq_unlock(irq);
}
