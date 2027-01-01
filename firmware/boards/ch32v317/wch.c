/* SPDX-License-Identifier: BSD-3-Clause */
#include "board_hal.h"
#include "platform.h"
#include "probex_pal.h"
#include "probex_usb.h"
#include "wch_rvswd.h"
#include "wch_sdi.h"

#ifdef CH32_WIRE_TIMING
volatile unsigned edges[2][53][2];
#define TRACE_EDGE(i, phase, t) (edges[tick < 500][i][phase] = (t))
#else
#define TRACE_EDGE(i, phase, t) ((void)0)
#endif
enum mode { FREE, SINGLE, DUAL };
static volatile enum mode owner;
static unsigned tick;
static bool narrow;
enum { IO = 1, CLK = 4, INPUT = 4, OUTPUT = 3, CLOCK_OUT = 3 };
static inline unsigned now(void)
{
    return probex_pal_cycles32_now();
}
static inline void wait_until(unsigned t)
{
    while ((int32_t)(now() - t) < 0) {
    }
}
static inline bool high(void)
{
    return GPIOC->INDR & IO;
}
static inline void pins(unsigned data, unsigned clk)
{
    GPIOC->CFGLR = (GPIOC->CFGLR & ~0xf0fU) | data | (clk << 8);
}
void probex_board_debug_pins_release(void)
{
    owner = FREE;
    pins(INPUT, INPUT);
}
static probex_status_t acquire(enum mode mode, unsigned hz)
{
    uint32_t irq = probex_pal_irq_lock();
    probex_board_debug_pins_release();
    if (probex_usb_protocol_reset_pending()) {
        probex_pal_irq_unlock(irq);
        return PROBER_STATUS_CANCELLED;
    }
    tick = SystemCoreClock / hz;
    owner = mode;
    if (mode == DUAL) {
        GPIOC->BSHR = IO | CLK;
        pins(OUTPUT, CLOCK_OUT);
    } else
        GPIOC->BCR = IO;
    probex_pal_irq_unlock(irq);
    return PROBER_STATUS_OK;
}
probex_status_t probex_wch_rvswd_start(uint32_t hz, bool early)
{
    narrow = early;
    if (!wch_rvswd_clock_supported(hz))
        return PROBER_STATUS_INVALID_ARGUMENT;
    probex_status_t st = acquire(DUAL, hz);
    if (st != PROBER_STATUS_OK)
        return st;
    for (unsigned i = 0; i < 100; i++) {
        GPIOC->BCR = CLK;
        wait_until(now() + tick / 2);
        GPIOC->BSHR = CLK;
        wait_until(now() + tick / 2);
    }
    GPIOC->BCR = CLK | IO;
    wait_until(now() + tick);
    GPIOC->BSHR = CLK;
    wait_until(now() + tick);
    GPIOC->BSHR = IO;
    wait_until(now() + tick);
    GPIOC->BCR = CLK;
    return PROBER_STATUS_OK;
}
void probex_wch_rvswd_stop(void)
{
    if (owner == DUAL)
        probex_board_debug_pins_release();
}
probex_status_t probex_wch_rvswd_run(const uint8_t *s, unsigned count, bool stop, const uint32_t *word,
                                     wch_rvswd_capture_t *reply)
{
    if (!s || count != 52 || !stop || !reply)
        return PROBER_STATUS_INVALID_ARGUMENT;
    if (owner != DUAL)
        return PROBER_STATUS_NOT_CONFIGURED;
    unsigned half = tick / 2, data = 0, tail = 0;
    uint32_t irq = probex_pal_irq_lock();
    GPIOC->BSHR = CLK;
    wait_until(now() + tick);
    GPIOC->BCR = IO;
    wait_until(now() + 2 * tick);
    // Falling edge precedes direction changes. Add a low stop bit before STOP.
    unsigned next = now() + half;
    for (unsigned i = 0; i <= count; i++) {
        unsigned v = i == count ? 0 : s[i];
        if (v == WCH_RVSWD_PAYLOAD_BIT)
            v = (*word >> (45 - i)) & 1;
        if (owner != DUAL || probex_usb_protocol_reset_pending()) {
            probex_board_debug_pins_release();
            probex_pal_irq_unlock(irq);
            return PROBER_STATUS_CANCELLED;
        }
        wait_until(next);
        GPIOC->BCR = CLK;
        unsigned start = now();
        TRACE_EDGE(i, 0, start);
        wait_until(start + 12);
        if (v == WCH_RVSWD_RELEASE)
            pins(INPUT, CLOCK_OUT);
        else {
            if (v)
                GPIOC->BSHR = IO;
            else
                GPIOC->BCR = IO;
            pins(OUTPUT, CLOCK_OUT);
        }
        // Service USART2 during low phases without stretching the sampling window.
        if (!(i % 3))
            service_uart();
        wait_until(next + half);
        GPIOC->BSHR = CLK;
        unsigned edge = now();
        TRACE_EDGE(i, 1, edge);
        if (i >= 14 && i < 50) {
            wait_until(edge + (narrow ? half / 8 : half / 2));
            if (i < 46)
                data = (data << 1) | high();
            else
                tail = (tail << 1) | high();
        }
        next += tick;
        // Preserve an adequate high phase if UART service extended the low phase.
        unsigned earliest = edge + half * 2 / 3;
        if ((int32_t)(next - earliest) < 0)
            next = earliest;
    }
    wait_until(next);
    // L103 requires idle SWCLK low across host scheduling gaps.
    GPIOC->BSHR = IO;
    wait_until(now() + tick);
    GPIOC->BCR = CLK;
    probex_pal_irq_unlock(irq);
    *reply = (wch_rvswd_capture_t){data, tail << 4};
    return owner == DUAL ? PROBER_STATUS_OK : PROBER_STATUS_CANCELLED;
}
probex_status_t probex_wch_rvswd_data1_triple(uint32_t data[2], bool write, bool pullup, uint32_t *cs)
{
    return PROBER_STATUS_UNAVAILABLE;
}
probex_status_t probex_wch_sdi_start(uint32_t hz)
{
    return wch_sdi_clock_supported(hz) ? acquire(SINGLE, hz) : PROBER_STATUS_INVALID_ARGUMENT;
}
void probex_wch_sdi_stop(void)
{
    if (owner == SINGLE)
        probex_board_debug_pins_release();
}
// Drive low only. Mask interrupts through release and sampling, never across a frame.
static probex_status_t pulse(unsigned width, uint32_t *read, bool reset)
{
    uint32_t irq = probex_pal_irq_lock();
    if (owner != SINGLE || probex_usb_protocol_reset_pending() || !high()) {
        probex_board_debug_pins_release();
        probex_pal_irq_unlock(irq);
        return PROBER_STATUS_IO_FAULT;
    }
    pins(OUTPUT, INPUT);
    unsigned edge = now();
    if (reset)
        probex_pal_irq_unlock(irq);
    wait_until(edge + width);
    pins(INPUT, INPUT);
    if (read) {
        wait_until(edge + 5 * tick);
        *read = (*read << 1) | high();
    }
    if (!reset)
        probex_pal_irq_unlock(irq);
    unsigned end = edge + (reset ? 548 : 64) * tick;
    while (!high())
        if ((int32_t)(now() - end) >= 0) {
            probex_board_debug_pins_release();
            return PROBER_STATUS_TIMEOUT;
        }
    wait_until(edge + (reset ? 548 : 12) * tick);
    return owner == SINGLE ? PROBER_STATUS_OK : PROBER_STATUS_CANCELLED;
}
probex_status_t probex_wch_sdi_reset(void)
{
    wait_until(now() + 4 * tick);
    return pulse(512 * tick, NULL, true);
}
static probex_status_t sdi_frame(uint8_t addr, uint32_t value, uint32_t *read, bool bypass)
{
    unsigned prefix = bypass ? 1 : 9, header = bypass ? 0 : 0x100 | (addr << 1) | !read;
    uint32_t rx = 0;
    for (unsigned i = 0; i < prefix + 32; i++) {
        bool one =
            i < prefix ? ((header >> (prefix - i - 1)) & 1) : read || ((value >> (prefix + 31 - i)) & 1);
        probex_status_t st = pulse(one ? tick * 9 / 8 : tick * 7, read && i >= prefix ? &rx : NULL, false);
        if (st != PROBER_STATUS_OK)
            return st;
    }
    wait_until(now() + 20 * tick);
    if (read)
        *read = rx;
    return PROBER_STATUS_OK;
}
probex_status_t probex_wch_sdi_frame(uint8_t address, uint32_t data, uint32_t *read, uint32_t *cs)
{
    probex_status_t status = sdi_frame(address, data, read, false);
    if (status != PROBER_STATUS_OK || !cs)
        return status;
    return sdi_frame(WCH_RVSWD_DMI_ABSTRACTCS, 0, cs, false);
}

probex_status_t probex_wch_sdi_bypass_read(uint32_t *read)
{
    return read ? sdi_frame(0, 0, read, true) : PROBER_STATUS_INVALID_ARGUMENT;
}

probex_status_t probex_wch_sdi_bypass_write(uint32_t data)
{
    return sdi_frame(0, data, NULL, true);
}

probex_status_t probex_wch_sdi_data0_batch(uint32_t *read, const uint8_t *write, size_t words, uint32_t *cs)
{
    if (words && (!!read == !!write || words > WCH_SDI_BATCH_WORDS))
        return PROBER_STATUS_INVALID_ARGUMENT;
    const bool repeat = write ? wch_sdi_can_bypass_write() : wch_sdi_can_bypass_read();
    for (size_t i = 0; i < words; ++i) {
        const uint32_t data = write ? probex_load_le32(write + i * 4U) : 0;
        probex_status_t status = sdi_frame(4, data, read ? read + i : NULL, i && repeat);
        if (status != PROBER_STATUS_OK)
            return status;
    }
    return cs ? sdi_frame(WCH_RVSWD_DMI_ABSTRACTCS, 0, cs, false) : PROBER_STATUS_OK;
}
