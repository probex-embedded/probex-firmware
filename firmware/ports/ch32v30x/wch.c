/* SPDX-License-Identifier: BSD-3-Clause */
#include "board_config.h"
#include "board_hal.h"
#include "platform.h"
#include "probex_pal.h"
#include "probex_usb.h"
#include "wch_rvswd.h"
#include "wch_sdi.h"

#ifdef CH32_WIRE_TIMING
volatile unsigned edges[2][53][2];
volatile unsigned payload_cycles[2];
#define TRACE_EDGE(i, phase, t) (edges[tick < 500][i][phase] = (t))
#else
#define TRACE_EDGE(i, phase, t) ((void)0)
#endif
enum mode { FREE, SINGLE, DUAL };
static volatile enum mode owner;
static unsigned tick;
static bool narrow;
enum {
    IO = 1U << WCH_IO_PIN,
    CLK = 1U << WCH_CLK_PIN,
    IO_CFG_MASK = 15U << WCH_IO_SHIFT,
    CLK_CFG_MASK = 15U << WCH_CLK_SHIFT,
    INPUT = 4,
    PULL = 8,
    OUTPUT = 1,
    CLOCK_OUT = 1,
};
static inline unsigned io_bshr(unsigned level)
{
    return (level << WCH_IO_PIN) | ((level ^ 1U) << (WCH_IO_PIN + 16U));
}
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
    return (WCH_GPIO->INDR & IO) != 0U;
}
static inline void pins(unsigned data, unsigned clk)
{
    WCH_GPIO_CFG = (WCH_GPIO_CFG & ~(IO_CFG_MASK | CLK_CFG_MASK)) |
                   (data << WCH_IO_SHIFT) | (clk << WCH_CLK_SHIFT);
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
        WCH_GPIO->BSHR = IO | CLK;
        pins(OUTPUT, CLOCK_OUT);
    } else
        WCH_GPIO->BCR = IO;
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
        WCH_GPIO->BCR = CLK;
        wait_until(now() + tick / 2);
        WCH_GPIO->BSHR = CLK;
        wait_until(now() + tick / 2);
    }
    WCH_GPIO->BCR = CLK | IO;
    wait_until(now() + tick);
    WCH_GPIO->BSHR = CLK;
    wait_until(now() + tick);
    WCH_GPIO->BSHR = IO;
    wait_until(now() + tick);
    WCH_GPIO->BCR = CLK;
    return PROBER_STATUS_OK;
}
void probex_wch_rvswd_stop(void)
{
    if (owner == DUAL)
        probex_board_debug_pins_release();
}
// Short frames always enter and leave with SWIO driven and SWCLK low.
// Schedule data bits from absolute deadlines. Give turnaround its own low
// phase so a direction change never shortens the target's settling time.
typedef struct {
    unsigned period, half, sample, next;
#ifdef CH32_WIRE_TIMING
    unsigned index;
#endif
} wire_t;

static inline void fall(wire_t *w)
{
    wait_until(w->next);
    WCH_GPIO->BCR = CLK;
    TRACE_EDGE(w->index, 0, now());
}
static inline void rise(wire_t *w)
{
    wait_until(w->next + w->half);
    WCH_GPIO->BSHR = CLK;
#ifdef CH32_WIRE_TIMING
    TRACE_EDGE(w->index, 1, now());
    w->index++;
#endif
    w->next += w->period;
}
static inline void transmit(wire_t *w, unsigned value, unsigned bits)
{
    value <<= 32 - bits;
    do {
        unsigned level = value >> 31;
        fall(w);
        __asm__ volatile(".rept 8; nop; .endr");
        WCH_GPIO->BSHR = io_bshr(level);
        rise(w);
        value <<= 1;
    } while (--bits);
}
static inline unsigned receive(wire_t *w, unsigned bits)
{
    unsigned value = 0;
    do {
        fall(w);
        rise(w);
        wait_until(w->next - w->half + w->sample);
        value = (value << 1) | high();
    } while (--bits);
    return value;
}

// Consume the first clock of a new phase. Preload the latch before driving.
static inline void turn(wire_t *w, unsigned cfg, unsigned level)
{
    fall(w);
    wait_until(now() + 16);
    const unsigned io_mode = (cfg >> WCH_IO_SHIFT) & 15U;
    if (io_mode == OUTPUT)
        WCH_GPIO->BSHR = io_bshr(level);
    WCH_GPIO_CFG = cfg;
    // Select the weak pull-up only after the output driver is off.
    if (io_mode == PULL)
        WCH_GPIO->BSHR = IO;
    unsigned settle = w->half < 54 ? 54 : w->half;
    w->next = now() + settle - w->half;
    rise(w);
}

// BCR falls before BSHR changes data. Each MSB selects either IO (set)
// or IO << 16 (clear) with no data-dependent branch.
// clang-format off
#define PAD(n) ".rept " #n "; nop; .endr; "
#define TX_BITS(lo, hi) \
    __asm__ volatile(".option push; .option norvc; .balign 4; " \
        "1: sw %[clk],20(%[port]); srai t0,%[v],31; and t0,t0,%[mask]; " \
        "xor t0,t0,%[reset]; sw t0,16(%[port]); " PAD(lo) \
        "sw %[clk],16(%[port]); slli %[v],%[v],1; addi %[n],%[n],-1; " PAD(hi) \
        "bnez %[n],1b; .option pop" \
        : [v] "+&r"(value), [n] "+&r"(bits) \
        : [port] "r"(WCH_GPIO), [clk] "r"(CLK), [mask] "r"(IO | (IO << 16)), [reset] "r"(IO << 16) \
        : "t0", "memory")
#if WCH_IO_PIN == 0
#define RX_BITS(lo, hi) \
    __asm__ volatile(".option push; .option norvc; .balign 4; " \
        "1: sw %[clk],20(%[port]); slli %[v],%[v],1; " PAD(lo) \
        "sw %[clk],16(%[port]); addi %[n],%[n],-1; " PAD(hi) \
        "lw t0,8(%[port]); andi t0,t0,1; or %[v],%[v],t0; " \
        "bnez %[n],1b; .option pop" \
        : [v] "+&r"(value), [n] "+&r"(bits) \
        : [port] "r"(WCH_GPIO), [clk] "r"(CLK) : "t0", "memory")
#else
#define RX_BITS(lo, hi) \
    __asm__ volatile(".option push; .option norvc; .balign 4; " \
        "1: sw %[clk],20(%[port]); slli %[v],%[v],1; " PAD(lo) \
        "sw %[clk],16(%[port]); addi %[n],%[n],-1; " PAD(hi) \
        "lw t0,8(%[port]); srli t0,t0,%[shift]; andi t0,t0,1; or %[v],%[v],t0; " \
        "bnez %[n],1b; .option pop" \
        : [v] "+&r"(value), [n] "+&r"(bits) \
        : [port] "r"(WCH_GPIO), [clk] "r"(CLK), [shift] "i"(WCH_IO_PIN) : "t0", "memory")
#endif
// clang-format on
static __attribute__((noinline)) void fast_tx(unsigned value, unsigned period, unsigned bits)
{
#ifdef CH32_WIRE_TIMING
    unsigned count = bits, t = now();
#endif
    switch (period) {
    case 48:
        TX_BITS(17, 20);
        break;
    case 36:
        TX_BITS(11, 14);
        break;
    case 24:
        TX_BITS(5, 8);
        break;
    case 18:
        TX_BITS(2, 5);
        break;
    default: // 10 MHz nominal, 15 core cycles per bit
        TX_BITS(0, 4);
        break;
    }
#ifdef CH32_WIRE_TIMING
    if (count == 32)
        payload_cycles[0] = now() - t;
#endif
}
static unsigned fast_rx(unsigned bits, unsigned period)
{
    unsigned value = 0;
#ifdef CH32_WIRE_TIMING
    unsigned count = bits, t = now();
#endif
    switch (period) {
#if WCH_IO_PIN == 0
    case 48:
        RX_BITS(21, 15);
        break;
    case 36:
        RX_BITS(15, 9);
        break;
    case 24:
        RX_BITS(9, 3);
        break;
    case 18:
        RX_BITS(5, 0);
        break;
    default: // 10 MHz nominal
        RX_BITS(2, 0);
        break;
#else
    case 48:
        RX_BITS(21, 14);
        break;
    case 36:
        RX_BITS(15, 8);
        break;
    case 24:
        RX_BITS(9, 2);
        break;
    case 18:
        RX_BITS(4, 0);
        break;
    default: // 10 MHz nominal
        RX_BITS(1, 0);
        break;
#endif
    }
#ifdef CH32_WIRE_TIMING
    if (count == 32)
        payload_cycles[1] = now() - t;
#endif
    return value;
}

// The target needs more time to release SWIO for ACK than for data.
static inline void status_timing(wire_t *w)
{
    if (tick < 144) {
        w->next = now() + 72;
        w->period = 144;
        w->half = 72;
        w->sample = 46;
    }
}

probex_status_t probex_wch_rvswd_short(uint8_t header, uint32_t data, bool early,
                                       wch_rvswd_capture_t *reply)
{
    // L103 needs the prefix released one slot early at MHz rates.
    // The common attach retry still toggles the selected handoff.
    if (tick <= 144 && !narrow)
        early = !early;
    const bool write = header & 1U;
    const unsigned prefix = ((unsigned)header << 1) | __builtin_parity(header);
    const unsigned parity = __builtin_parity(data);
    const unsigned phase = tick < 72 ? 72 : tick;
    const unsigned half = phase / 2;
    wire_t w = {.period = phase, .half = half, .sample = narrow ? half / 8 : half / 2};
    uint32_t irq = probex_pal_irq_lock();
    if (owner != DUAL || probex_usb_protocol_reset_pending()) {
        probex_pal_irq_unlock(irq);
        return PROBER_STATUS_CANCELLED;
    }
    bool paused = uart_tx_quiet();
    const unsigned output = WCH_GPIO_CFG;
    const unsigned input = (output & ~IO_CFG_MASK) | (PULL << WCH_IO_SHIFT);
    WCH_GPIO->BSHR = CLK;
    wait_until(now() + tick);
    WCH_GPIO->BCR = IO;
    w.next = now() + 2 * tick;
    if (tick < 72) {
        wait_until(w.next);
        fast_tx(prefix << 23, tick, 9);
#ifdef CH32_WIRE_TIMING
        w.index += 9;
#endif
        w.next = now() + half;
    } else
        transmit(&w, prefix, 9);
    turn(&w, input, 0);
    receive(&w, 2);
    turn(&w, output, 0);
    unsigned payload = 0, tail;
    if (write) {
        transmit(&w, 1, 1);
        if (tick < 72) {
            wait_until(w.next);
            fast_tx(data, tick, 32);
#ifdef CH32_WIRE_TIMING
            w.index += 32;
#endif
            w.next = now() + half;
        } else
            transmit(&w, data, 32);
        transmit(&w, parity, 1);
        turn(&w, input, parity);
        status_timing(&w);
        tail = receive(&w, 2);
    } else {
        if (!early)
            transmit(&w, 1, 1);
        turn(&w, input, !early);
        if (!early) {
            wait_until(w.next - half + w.sample);
            payload = high();
        }
        unsigned remaining = early ? 32 : 31;
        if (tick < 72) {
            wait_until(w.next);
            payload = (payload << 31) | fast_rx(remaining, tick);
#ifdef CH32_WIRE_TIMING
            w.index += remaining;
#endif
            w.next = now() + half;
        } else
            payload = (payload << 31) | receive(&w, remaining);
        tail = receive(&w, 1) << 3;
        status_timing(&w);
        tail |= receive(&w, 3);
    }
    turn(&w, output, 1);
    transmit(&w, 2, 2);
    wait_until(w.next);
    // L103 requires idle SWCLK low across host scheduling gaps.
    WCH_GPIO->BSHR = IO;
    wait_until(now() + tick);
    WCH_GPIO->BCR = CLK;
    if (paused)
        uart_tx_resume();
    probex_pal_irq_unlock(irq);
    *reply = (wch_rvswd_capture_t){payload, tail << 4};
    return owner == DUAL && !probex_usb_protocol_reset_pending() ? PROBER_STATUS_OK
                                                                 : PROBER_STATUS_CANCELLED;
}
bool probex_wch_rvswd_can_batch(void)
{
    return !narrow && tick <= 72;
}

probex_status_t probex_wch_rvswd_data1_triple(uint32_t data[2], bool write, bool pullup, uint32_t *cs)
{
    if (!probex_wch_rvswd_can_batch())
        return PROBER_STATUS_UNAVAILABLE;
    for (unsigned i = 0; i < 2; i++) {
        probex_status_t st = wch_rvswd_exchange(4U + i, write ? data[i] : 0, write ? NULL : data + i);
        if (st != PROBER_STATUS_OK)
            return st;
    }
    return cs ? wch_rvswd_exchange(WCH_RVSWD_DMI_ABSTRACTCS, 0, cs) : PROBER_STATUS_OK;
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
// Drive low only. Mask interrupts through release and sampling, never across a
// frame.
static probex_status_t pulse(unsigned width, uint32_t *read, bool reset)
{
    uint32_t irq = probex_pal_irq_lock();
    if (owner != SINGLE || probex_usb_protocol_reset_pending() || !high()) {
        probex_board_debug_pins_release();
        probex_pal_irq_unlock(irq);
        return PROBER_STATUS_IO_FAULT;
    }
    // Clear the latch before driving. Return to input before enabling
    // the weak pull-up so SWIO never drives high during target replies.
    const unsigned base = WCH_GPIO_CFG & ~IO_CFG_MASK;
    WCH_GPIO->BCR = IO;
    WCH_GPIO_CFG = base | (OUTPUT << WCH_IO_SHIFT);
    unsigned edge = now();
    if (reset)
        probex_pal_irq_unlock(irq);
    if (width)
        wait_until(edge + width);
    WCH_GPIO_CFG = base | (INPUT << WCH_IO_SHIFT);
    WCH_GPIO->BSHR = IO;
    WCH_GPIO_CFG = base | (PULL << WCH_IO_SHIFT);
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
    // At 8 MHz the GPIO handoff itself supplies the short low pulse.
    const unsigned short_low = tick == 18 ? 0 : tick * 9 / 8;
    unsigned prefix = bypass ? 1 : 9, header = bypass ? 0 : 0x100 | (addr << 1) | !read;
    uint32_t rx = 0;
    for (unsigned i = 0; i < prefix + 32; i++) {
        bool one =
            i < prefix ? ((header >> (prefix - i - 1)) & 1) : read || ((value >> (prefix + 31 - i)) & 1);
        probex_status_t st = pulse(one ? short_low : tick * 7, read && i >= prefix ? &rx : NULL, false);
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
