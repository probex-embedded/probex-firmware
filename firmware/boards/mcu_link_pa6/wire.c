// SPDX-License-Identifier: BSD-3-Clause
#include "board_hal.h"
#include "board_pins.h"
#include "fsl_iocon.h"
#include "arm_jtag.h"
#include "jtag_gpio.h"
#include "cjtag_gpio.h"
#include "debug_transport_stream.h"
#include "probex_pal.h"
#include "probex_watchdog.h"
#include "probex_usb.h"
#include "swd_wire.h"
#include <string.h>

#define SCAN_RAM __attribute__((section(".ramfunc.pa6"), noinline))
#include "fast_gpio.h"
#define MPIN0 (&GPIO->MPIN[0])
#define DIO_IN (&GPIO->B[0][PA6_DIO])
#define TDO_IN (&GPIO->B[0][PA6_TDO])
_Static_assert(PA6_CLK == 0 && PA6_DIO == 2 && PA6_TDI == 1 && PA6_TDO == 3 && PA6_DIO_TX == 28, "PA6 mapping");
_Static_assert(offsetof(GPIO_Type, MPIN) == 0x2180 && offsetof(GPIO_Type, MASK) == 0x2080 &&
               offsetof(GPIO_Type, PIN) == 0x2100 && offsetof(GPIO_Type, DIRSET) == 0x2380 &&
               offsetof(GPIO_Type, DIRCLR) == 0x2400, "fast_gpio.S register offsets");
uint32_t pa6_gpio_ticks[4];
volatile uint32_t pa6_drw_stats[6];

#define FAST_CODE __attribute__((section(".pa6_fast.c"), noinline))
static bool accelerated;
bool pa6_swd_accelerated(void) { return accelerated; }

typedef struct {
    const uint8_t *source;
    uint16_t size, rx, jt, read, write, jtag_drw;
} rate_image_t;
extern const rate_image_t pa6_images[];
extern const uint16_t pa6_wait_code[];
_Static_assert(sizeof(rate_image_t) == 16, "fast_gpio.S descriptor");

typedef struct {
    pa6_gpio_fn *tx, *rx, *jt;
    __typeof__(pa6_drw_read) *read;
    __typeof__(pa6_drw_write) *write;
    __typeof__(pa6_jtag_drw) *jtag_drw;
} gpio_kernel_t;
static gpio_kernel_t kernel;
static unsigned loaded;
typedef void rv_frame_fn(volatile uint32_t *, volatile uint8_t *, uint32_t *, unsigned);
static rv_frame_fn *rv_frame;
__attribute__((section(".pa6_slot"), aligned(4))) static uint8_t rate_slot[8000];
uint16_t pa6_periods[18][4];
uint16_t pa6_rv_ticks[4];

static bool copy_checked(uint8_t *dst, const void *src, size_t bytes)
{
    memcpy(dst, src, bytes);
    return !memcmp(dst, src, bytes);
}

/* Each slow half calls a suffix of the same register-neutral delay.
 * 750 MOVs and BX LR cover the 100 kHz setting. */
static bool delay_half(uint8_t *dst, unsigned extra)
{
    const unsigned overhead = 3;
    if (extra < overhead || extra > 750) return false;
    unsigned moves = extra - overhead;
    return copy_checked(dst, pa6_wait_code + 750 - moves, 2 * (moves + 1));
}

static bool select_period(unsigned cycles, bool rv)
{
    /* Separate cache keys even when switching transports at the same Hz.
     * Only the generic JTAG path uses the delayed TDO slot. */
    bool use_rv = rv && (cycles == 5 || cycles == 6 || cycles == 8 || cycles == 9 || cycles == 10);
    if (cycles == loaded && use_rv == (rv_frame != NULL)) return true;
    loaded = 0;
    rv_frame = NULL;
    if (use_rv) {
        extern const struct { const uint8_t *source; uint16_t size, frame; } pa6_rv_images[5];
        unsigned i = cycles <= 6 ? cycles - 5 : cycles - 6;
        unsigned size = pa6_rv_images[i].size;
        if (size > sizeof(rate_slot) || !copy_checked(rate_slot, pa6_rv_images[i].source, size))
            return false;
        __DSB();
        __ISB();
        rv_frame = (rv_frame_fn *)((uintptr_t)(rate_slot + pa6_rv_images[i].frame) | 1U);
        kernel = (gpio_kernel_t){.jt = (pa6_gpio_fn *)((uintptr_t)rate_slot | 1U)};
    } else if (cycles == 5) {
        kernel = (gpio_kernel_t){pa6_fast_tx, pa6_fast_rx, pa6_fast_jtag,
                                pa6_drw_read, pa6_drw_write, pa6_jtag_drw};
    } else {
        static const uint8_t direct[] = {6, 8, 9, 10, 13, 15, 17};
        unsigned i = 0;
        while (i < sizeof(direct) && direct[i] != cycles) ++i;
        const rate_image_t *image = &pa6_images[i];
        unsigned size = image->size;
        if (size > sizeof(rate_slot) || !copy_checked(rate_slot, image->source, size)) return false;
        if (i == sizeof(direct)) {
            if (size + 3008 > sizeof(rate_slot) ||
                !delay_half(rate_slot + size, cycles / 2 - 2) ||
                !delay_half(rate_slot + size + 1504, (cycles + 1) / 2 - 3)) return false;
        }
        __DSB();
        __ISB();
        uintptr_t base = (uintptr_t)rate_slot | 1U;
        kernel = (gpio_kernel_t){(pa6_gpio_fn *)base, (pa6_gpio_fn *)(base + image->rx),
            (pa6_gpio_fn *)(base + image->jt), (__typeof__(kernel.read))(base + image->read),
            (__typeof__(kernel.write))(base + image->write),
            (__typeof__(kernel.jtag_drw))(base + image->jtag_drw)};
    }
    loaded = cycles;
    return true;
}

/* Subtract identical entry, suffix dispatch, and exit overhead. Measure
 * only whole pairs so both entry points have the same alignment. */
static FAST_CODE unsigned elapsed(pa6_gpio_fn *fn, unsigned count, volatile uint8_t *input)
{
    uint32_t best = UINT32_MAX;
    unsigned repeat = loaded <= 30 ? 32 : loaded <= 150 ? 8 : 1;
    for (unsigned pass = 0; pass < 3; ++pass) {
        uint32_t start = CTIMER0->TC;
        for (unsigned i = 0; i < repeat; ++i)
            fn(MPIN0, input, 0, count);
        __DSB();
        uint32_t ticks = CTIMER0->TC - start;
        if (ticks < best) best = ticks;
    }
    return (best + repeat / 2) / repeat;
}

static void measure_periods(void)
{
    static const uint16_t periods[] = {1500, 750, 300, 150, 75, 50, 38, 30, 25,
                                       19, 17, 15, 13, 10, 9, 8, 6, 5};
    _Static_assert(sizeof(periods) == sizeof(pa6_periods) / 4, "clock diagnostic");
    for (unsigned i = 0; i < sizeof(periods)/sizeof(periods[0]); ++i) {
        if (!select_period(periods[i], false)) probex_fatal_reset(0x52415445, i, 0);
        pa6_periods[i][0] = periods[i];
        pa6_periods[i][1] = elapsed(kernel.tx, 32, DIO_IN) - elapsed(kernel.tx, 2, DIO_IN);
        pa6_periods[i][2] = elapsed(kernel.rx, 32, DIO_IN) - elapsed(kernel.rx, 2, DIO_IN);
        pa6_periods[i][3] = elapsed(kernel.jt, 8, TDO_IN) - elapsed(kernel.jt, 2, TDO_IN);
    }
    /* Keep the existing Arm timing table intact. Measure the delayed
     * RV kernels independently with MPIN still masked. */
    for (unsigned i = 0; i < 4; ++i) {
        if (!select_period(periods[14 + i], true)) probex_fatal_reset(0x52565444, i, 0);
        pa6_rv_ticks[i] = elapsed(kernel.jt, 8, TDO_IN) - elapsed(kernel.jt, 2, TDO_IN);
    }
}

void pa6_fast_init(void)
{
    extern uint8_t __fast_begin[], __fast_end[], __fast_flash[];
    size_t n = (uintptr_t)__fast_end - (uintptr_t)__fast_begin;
    memcpy(__fast_begin, __fast_flash, n);
    __DSB();
    __ISB();
    if (memcmp(__fast_begin, __fast_flash, n) || (GPIO->DIR[0] & PA6_SCAN_MASK))
        probex_fatal_reset(0x46475049, 0, 0);
    /* Exercise the same unrolled bit bodies, never enabling a pad. */
    GPIO->MASK[0] = UINT32_MAX;
    __DSB();
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t best = UINT32_MAX;
        for (unsigned repeat = 0; repeat < 4; ++repeat) {
            uint32_t t = pa6_gpio_time(MPIN0, i == 3 ? TDO_IN : DIO_IN, &CTIMER0->TC, i);
            if (t < best) best = t;
        }
        pa6_gpio_ticks[i] = best;
    }
    accelerated = probex_board_info()->jtag_max_clock_hz == 30000000U;
    if (accelerated) measure_periods();
}

enum link { OFF, SWD, JTAG, ARM_JTAG };
static volatile enum link active;
static uint32_t rate, half_period;
/* CPU1-only receipt, reset on entry to each managed AP window. */
static bool window_wait;
bool pa6_swd_window_wait(void) { return window_wait; }
static probex_usb_reset_guard_t reset_guard;

/* PA6 has no deferred USB IRQ. These are the same two live atomic flags
 * tested by probex_usb_protocol_reset_pending(), bound at acquisition. */
static inline __attribute__((always_inline)) bool cancelled(void)
{
    return *reset_guard.requested || *reset_guard.rx_overflow;
}

bool probex_board_jtag_clock_supported(uint32_t hz)
{
    if (!probex_board_debug_gpio_available()) return false;
    if (accelerated) {
        if (hz < 1000000U) return hz == 100000U || hz == 200000U || hz == 500000U;
        unsigned mhz = hz / 1000000U;
        return mhz <= 30 && hz == mhz * 1000000U && (PA6_GPIO_MHZ & (1U << mhz));
    }
    if (hz == 2000000 || hz == 4000000) return true;
    return hz == 100000 || hz == 500000 || hz == 1000000;
}

bool probex_board_arm_jtag_rate_supported(uint32_t hz) { return probex_board_jtag_clock_supported(hz); }
bool probex_wire_jtag_prepare(uint32_t hz) { return probex_board_jtag_clock_supported(hz); }
bool probex_swd_rate_supported(uint32_t hz) { return probex_board_jtag_clock_supported(hz); }
bool probex_board_swd_prepare_clock(uint32_t hz) { return probex_swd_rate_supported(hz); }

void probex_board_jtag_get_supported_frequency_bitmap(uint32_t words[4])
{
    words[0] = probex_board_info()->arm_jtag_clock_bitmap_word0;
    words[1] = probex_board_info()->arm_jtag_clock_bitmap_word1;
    words[2] = 0;
    words[3] = probex_board_info()->arm_jtag_clock_bitmap_word3;
}

uint32_t probex_board_jtag_half_period_cycles(uint32_t hz)
{
    if (!probex_board_jtag_clock_supported(hz)) return 0;
    /* Never round a half period down (12.5 ticks at 4 MHz). */
    return (probex_pal_cycles_hz() + 2U * hz - 1U) / (2U * hz);
}

/* Change U4 DIR only while P0_2 is input. Allow at least 100 ns for
 * the old driver to turn off before enabling the new one or clocking. */
static inline bool data_direction(bool drive, bool first)
{
    if (drive) GPIO->B[0][PA6_DIO] = first;
    if (((GPIO->DIR[0] & PA6_BIT(PA6_DIO)) != 0) == drive) return true;
    if (!drive) GPIO->DIRCLR[0] = PA6_BIT(PA6_DIO);
    GPIO->B[0][PA6_DIO_TX] = drive;
    __DSB();
    uint32_t start = probex_pal_cycles32_now();
    while ((uint32_t)(probex_pal_cycles32_now() - start) < PA6_TURN_TICKS) {}
    if (((GPIO->PIN[0] & PA6_BIT(PA6_DIO_TX)) != 0) != drive) {
        probex_board_debug_pins_release();
        return false;
    }
    if (drive) GPIO->DIRSET[0] = PA6_BIT(PA6_DIO);
    return true;
}

void probex_board_debug_pins_release(void)
{
    active = OFF;
    /* A USB reset can interrupt the SRAM loop even between two edges.
     * Block any remaining MPIN writes before parking U3 and releasing U4. */
    GPIO->MASK[0] = UINT32_MAX;
    GPIO->CLR[0] = PA6_BIT(PA6_CLK);
    GPIO->DIRCLR[0] = PA6_SCAN_MASK;
    GPIO->CLR[0] = PA6_BIT(PA6_DIO_TX);
    pa6_cjtag_forget();
}

void probex_board_debug_pins_emergency_disable(void)
{
    probex_board_debug_pins_release();
    probex_board_target_reset_release();
}

void probex_wire_emergency_disable(void) { probex_board_debug_pins_emergency_disable(); }
void probex_board_debug_pins_park(void) { probex_board_debug_pins_release(); }
void probex_board_debug_pins_clear_park(void) {}

static volatile bool swo_held;
bool probex_swo_held(void) { return swo_held; }

/* CPU1 owns IOCON. Serialize changes with the mailbox park handler. */
bool pa6_swo_mux(bool enable)
{
    uint32_t irq = probex_pal_irq_lock();
    bool ok = !enable || ((active == OFF || active == SWD) && !cjtag_gpio_is_acquired() &&
                          !probex_usb_protocol_reset_pending());
    if (ok) {
        unsigned func = enable ? IOCON_FUNC1 : IOCON_FUNC0;
        volatile uint32_t *pad = &IOCON->PIO[0][PA6_TDO];
        *pad = (*pad & ~IOCON_PIO_FUNC_MASK) | func;
        __DSB();
        ok = (*pad & IOCON_PIO_FUNC_MASK) == func;
        swo_held = enable && ok;
    }
    probex_pal_irq_unlock(irq);
    return ok;
}

static bool acquire(enum link mode, uint32_t hz)
{
    if (mode != SWD && probex_swo_held()) return false;
    uint32_t half = probex_board_jtag_half_period_cycles(hz);
    /* CPU1 alone uses this slot. Keep mailbox cancellation enabled while
     * copying. The IRQ handler only parks pins and cannot call a kernel. */
    if (half && accelerated && !select_period((150000000U + hz - 1U) / hz, mode == JTAG)) {
        probex_board_debug_pins_release();
        return false;
    }
    uint32_t irq = probex_pal_irq_lock();
    bool ok = half && !probex_usb_protocol_reset_pending();
    if (ok) {
        probex_board_debug_pins_release();
        reset_guard = probex_usb_bind_reset_guard();
        rate = hz;
        half_period = half;
        for (unsigned pin = PA6_CLK; pin <= PA6_DIO; ++pin) {
            uint32_t ctl = IOCON->PIO[0][pin] & ~IOCON_PIO_SLEW_MASK;
            IOCON->PIO[0][pin] = hz >= 8000000U ? ctl | IOCON_PIO_SLEW_MASK : ctl;
        }
        GPIO->MASK[0] = ~PA6_SCAN_MASK;
        GPIO->MPIN[0] = PA6_BIT(PA6_TDI) | PA6_BIT(PA6_DIO);
        GPIO->DIRSET[0] = PA6_BIT(PA6_CLK);
        if (mode != SWD) {
            GPIO->DIRSET[0] = PA6_BIT(PA6_TDI);
            ok = data_direction(true, true);
        }
        if (ok) active = mode;
    }
    probex_pal_irq_unlock(irq);
    return ok;
}

bool probex_board_debug_pins_acquire(uint32_t hz) { return acquire(JTAG, hz); }
bool probex_wire_arm_jtag_start(uint32_t hz) { return acquire(ARM_JTAG, hz); }
bool probex_wire_arm_jtag_active(void) { return active == ARM_JTAG; }
void probex_wire_arm_jtag_stop(void) { if (active == ARM_JTAG) probex_board_debug_pins_release(); }
bool probex_swd_start(uint32_t hz) { return acquire(SWD, hz); }
bool probex_swd_start_sequence(uint32_t hz) { return acquire(SWD, hz); }
void probex_swd_stop(void) { if (active == SWD) probex_board_debug_pins_release(); }

bool probex_board_swj_pins(bool jtag, uint8_t output, uint8_t select, uint8_t *sample)
{
    uint32_t irq = probex_pal_irq_lock();
    bool ok = sample && active != OFF && jtag == (active != SWD) && !probex_usb_protocol_reset_pending();
    if (ok && (select & 2U)) ok = data_direction(true, (output & 2U) != 0);
    if (ok) {
        if (jtag && (select & 4U)) GPIO->B[0][PA6_TDI] = (output >> 2) & 1U;
        if (select & 1U) {
            probex_pal_delay_us(1);
            GPIO->B[0][PA6_CLK] = output & 1U;
        }
    }
    if (ok) {
        probex_pal_delay_us(1);
        uint32_t p = GPIO->PIN[0];
        *sample = (p & 1U) | ((p & 4U) >> 1);
        if (jtag) *sample |= ((p & 2U) << 1) | (p & 8U);
    }
    probex_pal_irq_unlock(irq);
    return ok;
}

static inline bool clock_low(void)
{
    GPIO->B[0][PA6_CLK] = 0;
    return true;
}

/* Each low-phase store sets the clock and both data bits atomically.
 * Time from the actual edge so an interrupt never shortens the next pulse. */
static inline __attribute__((always_inline)) void hold(uint32_t edge, unsigned half)
{
    while ((uint32_t)(probex_pal_cycles32_now() - edge) < half) {}
}

static inline __attribute__((always_inline)) unsigned rise(unsigned levels, uint32_t half, bool capture,
                                                          uint32_t *edge)
{
    GPIO->MPIN[0] = levels;
    hold(probex_pal_cycles32_now(), half);
    unsigned pins = capture ? GPIO->PIN[0] : 0;
    GPIO->MPIN[0] = levels | 1U;
    *edge = probex_pal_cycles32_now();
    return pins;
}

static inline __attribute__((always_inline)) unsigned clock_bit(unsigned levels, uint32_t half, bool capture)
{
    if (accelerated && active != SWD)
        return kernel.jt(MPIN0, TDO_IN, levels, 1) << PA6_TDO;
    uint32_t edge;
    unsigned pins = rise(levels, half, capture, &edge);
    hold(edge, half);
    return pins;
}

/* Bind both ends of the fold to the interval from the high edge timestamp
 * to the first timer poll. These compiler barriers emit no instructions. */
static inline __attribute__((always_inline)) unsigned parity_high(uint32_t value, uint32_t edge)
{
    __asm volatile ("" : "+r"(value) : "r"(edge) : "memory");
    unsigned parity = pa6_parity32(value);
    __asm volatile ("" : : "r"(parity) : "memory");
    return parity;
}

/* Always release SWDIO before the falling edge after Park. */
static FAST_CODE bool swd_turn(bool drive, bool first)
{
    uint32_t irq = probex_pal_irq_lock();
    bool ok = active == SWD && !cancelled() && data_direction(drive, first);
    probex_pal_irq_unlock(irq);
    return ok;
}

SCAN_RAM bool swd_wire_phase(unsigned half, unsigned clocks, bool drive, uint32_t tx,
                             uint32_t *capture, uint32_t *prefix)
{
    if (!half || clocks == 0 || clocks > 64) return false;
    if (!swd_turn(drive, tx & 1U)) return false;

    if (accelerated && !(drive && (capture || prefix))) {
        unsigned n = clocks > 32 ? 32 : clocks;
        uint32_t word = 0;
        if (drive) {
            kernel.tx(MPIN0, DIO_IN, tx, n);
            if (clocks > 32) kernel.tx(MPIN0, DIO_IN, pa6_parity32(tx), clocks-32);
        } else {
            word = kernel.rx(MPIN0, DIO_IN, 0, n);
            if (prefix && clocks >= 2) *prefix = word & 3;
            if (clocks > 32) {
                unsigned tail = clocks - 32;
                uint32_t hi = kernel.rx(MPIN0, DIO_IN, 0, tail);
                word = tail == 32 ? hi : (word >> tail) | (hi << (32-tail));
            }
            if (capture) *capture = word;
        }
        return active == SWD && !cancelled();
    }
    /* The common SWD packet engine sends 32 payload bits, parity and idle
     * in one phase. Raw sequences are split into chunks of at most 32. */
    uint32_t parity = drive && clocks > 32 ? pa6_parity32(tx) : 0;
    uint32_t rx = 0;
    for (unsigned i = 0; i < clocks; ++i) {
        if (active != SWD) return false;
        if (i == 32) tx = parity;
        uint32_t edge;
        unsigned pins = rise((tx & 1U) << PA6_DIO, half, capture || prefix, &edge);
        tx >>= 1;
        rx = (rx >> 1) | (((pins >> PA6_DIO) & 1U) << 31);
        if (prefix && i == 1) *prefix = rx >> 30;
        hold(edge, half);
    }
    if (capture) *capture = clocks < 32 ? rx >> (32 - clocks) : rx;
    return active == SWD && !probex_usb_protocol_reset_pending();
}

bool probex_swd_sequence(unsigned bits, bool drive, uint64_t tx, uint64_t *rx)
{
    return swd_wire_sequence(half_period, bits, drive, tx, rx);
}

/* The successful packet stays in SRAM from Start through Idle. The SWD
 * header and its parity are invariant for an entire DRW run. Only an
 * exceptional ACK needs the shared WAIT/FAULT/ORUN recovery path. */
static inline unsigned swd_header(unsigned request)
{
    unsigned nibble = request & 15U;
    return 0x81U | (nibble << 1) | (((0x6996U >> nibble) & 1U) << 5);
}

static inline __attribute__((always_inline)) bool swd_out(unsigned half, uint32_t value, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        if (active != SWD) return false;
        uint32_t edge;
        rise((value & 1U) << PA6_DIO, half, false, &edge);
        value >>= 1;
        hold(edge, half);
    }
    return true;
}

/* A scalar operation uses the same acknowledged transfer as a train.
 * Every accepted request already has one trailing idle. Keep the seven
 * additional idle clocks required by probex_swd_exchange. */
static FAST_CODE bool fast_packet(unsigned request, unsigned header, uint32_t *word,
                                  uint8_t *ack, unsigned idle, unsigned attempt)
{
    const bool read = request & SWD_REQ_READ;
    for (; attempt < SWD_MAX_ATTEMPTS; ++attempt) {
        *ack = 0U;
        if (active != SWD || cancelled()) return false;
        if (!(GPIO->DIR[0] & PA6_BIT(PA6_DIO)) && !swd_turn(true, true)) return false;
        unsigned rc = read ? kernel.read(MPIN0, DIO_IN, (uint8_t *)word, 256U | header)
                           : kernel.write(MPIN0, DIO_IN, (const uint8_t *)word, 256U | header);
        if (active != SWD || cancelled()) return false;
        if (!rc) {
            *ack = SWD_ACK_OK;
            if (idle > 1) kernel.tx(MPIN0, DIO_IN, 0, idle - 1);
            return active == SWD;
        }
        if ((rc & 255U) == 0x20) {
            probex_board_debug_pins_release();
            return false;
        }
        if ((rc & 255U) == 0x10) {
            *ack = SWD_ACK_OK;
            kernel.tx(MPIN0, DIO_IN, 0, 8);
            return false;
        }
        *ack = rc & 7U;
        if (!swd_wire_finish(3, request, word, *ack, idle)) return false;
        if (*ack != SWD_ACK_WAIT || (request & SWD_REQ_ORUN) ||
            attempt + 1U == SWD_MAX_ATTEMPTS) return true;
    }
    return false;
}

static SCAN_RAM bool swd_packet(unsigned request, unsigned header, uint32_t *word,
                                 uint8_t *ack, unsigned idle)
{
    const unsigned half = half_period;
    const bool read = request & SWD_REQ_READ;
    const uint32_t tx = read ? 0 : *word;
    if (accelerated) return fast_packet(request, header, word, ack, idle, 0);
    for (unsigned attempt = 0; attempt < SWD_MAX_ATTEMPTS; ++attempt) {
        *ack = 0U;
        if (!swd_turn(true, true) || !swd_out(half, header, 8) || !swd_turn(false, false))
            return false;
        clock_bit(0, half, false);  /* host to target */
        unsigned status = 0;
        uint32_t edge;
        for (unsigned i = 0; i < 3; ++i) {
            status |= ((rise(0, half, true, &edge) >> PA6_DIO) & 1U) << i;
            hold(edge, half);
        }
        unsigned tx_parity = 0;
        if (!read) {
            rise(0, half, false, &edge);
            tx_parity = parity_high(tx, edge);
            hold(edge, half);
        }
        if (active != SWD) return false;
        *ack = status;
        if (status != SWD_ACK_OK) {
            if (!swd_wire_finish(half, request, word, status, idle)) return false;
            if (status == SWD_ACK_WAIT && !(request & SWD_REQ_ORUN) &&
                attempt + 1U < SWD_MAX_ATTEMPTS) continue;
            return true;
        }

        if (!read) {
            /* The parity bit is followed by zeros in the same shift. */
            return swd_turn(true, tx & 1U) && swd_out(half, tx, 32) &&
                   swd_out(half, tx_parity, 1U + idle) && active == SWD;
        }
        uint32_t value = 0;
        for (unsigned i = 0; i < 32; ++i) {
            if (active != SWD) return false;
            unsigned sample = rise(0, half, true, &edge);
            value |= ((sample >> PA6_DIO) & 1U) << i;
            hold(edge, half);
        }
        unsigned parity = (rise(0, half, true, &edge) >> PA6_DIO) & 1U;
        bool valid = parity == parity_high(value, edge);
        hold(edge, half);
        clock_bit(0, half, false);  /* target to host */
        if (!swd_turn(true, false) || !swd_out(half, 0, valid ? idle : 8U) ||
            !valid || active != SWD) return false;
        *word = value;
        return true;
    }
    return false;
}

bool probex_swd_exchange(uint8_t request, uint32_t *data, uint8_t *ack, uint8_t *retries)
{
    if (retries) *retries = UINT8_MAX;
    uint32_t discard = 0;
    if (!ack || active != SWD) return false;
    uint32_t *word = data ? data : &discard;
    bool ok;
    if (accelerated)
        ok = fast_packet(request, swd_header(request), word, ack, 8, 0);
    else
        ok = swd_packet(request, swd_header(request), word, ack, 8);
    return clock_low() && ok && !probex_usb_protocol_reset_pending();
}

bool probex_swd_transfer(uint32_t hz, bool select, uint8_t request, uint32_t *data, uint8_t *ack)
{
    if (!ack) return false;
    *ack = 0U;
    if (!probex_swd_start(hz)) return false;
    bool ok = (!select || swd_wire_select_sequence(half_period)) && probex_swd_exchange(request, data, ack, NULL);
    probex_swd_stop();
    return ok;
}

/* One idle clock per accepted request in an ordered program. Only WAIT
 * retries the current packet. Never replay an accepted prefix. */
enum {
    SELECT_W = 8, CTRL_R = 6, RDBUFF_R = 14, CSW_R = 3, TAR_W = 5, DRW_W = 13, DRW_R = 15,
    BD1_W = 5, BD0_R = 3
};

/* Finish the rejected request only. Its WAIT counts toward the same
 * retry budget as a normal packet. Never replay the accepted prefix. */
static FAST_CODE bool fast_recover(unsigned request, uint32_t *word, uint8_t ack)
{
    if (active != SWD || cancelled()) return false;
    if (ack == 0x20) {
        probex_board_debug_pins_release();
        return false;
    }
    if (ack == 0x10) {
        kernel.tx(MPIN0, DIO_IN, 0, 8);
        return false;
    }
    if (!swd_wire_finish(3, request, word, ack, 1) || ack != SWD_ACK_WAIT ||
        !fast_packet(request, swd_header(request), word, &ack, 1, 1)) return false;
    if (ack == SWD_ACK_WAIT) window_wait = true;
    return ack == SWD_ACK_OK;
}

/* One checked transfer inside an open batch with DIO already driven.
 * Keep the data on the stack until the parity check succeeds. */
static inline __attribute__((always_inline)) bool fast_one(unsigned request, uint32_t *word)
{
    unsigned frame = 256U | swd_header(request);
    unsigned rc = request & SWD_REQ_READ ? kernel.read(MPIN0, DIO_IN, (uint8_t *)word, frame)
                                         : kernel.write(MPIN0, DIO_IN, (const uint8_t *)word, frame);
    return !rc || fast_recover(request, word, (uint8_t)rc);
}

static FAST_CODE bool fast_train(unsigned request, unsigned words, const uint8_t *write, uint8_t *read)
{
    const unsigned header = swd_header(request);
    if (words > 0xffffffU) return false;
    while (words) {
        /* Each successful train returns with DIO enabled. MPIN drives
         * Start on the falling edge as it does between adjacent words. */
        if (active != SWD || cancelled()) return false;
        if (!(GPIO->DIR[0] & PA6_BIT(PA6_DIO)) && !swd_turn(true, true)) return false;
        unsigned frame = (words << 8) | header;
        uint32_t start = CTIMER0->TC;
        unsigned result = write ? kernel.write(MPIN0, DIO_IN, write, frame)
                                : kernel.read(MPIN0, DIO_IN, read, frame);
        uint32_t elapsed = CTIMER0->TC - start;
        if (active != SWD || cancelled()) return false;
        if (!result) {
            if (words == 1) return true;
            volatile uint32_t *stats = pa6_drw_stats + (write ? 3 : 0);
            stats[0] += elapsed;
            stats[1] += words;
            stats[2]++;
            return true;
        }
        unsigned left = result >> 8;
        uint8_t ack = result & 255;
        if (!left || left > words) return false;
        unsigned offset = (words - left) * 4U;
        uint32_t word = write ? probex_load_le32(write + offset) : 0;
        if (!fast_recover(request, &word, ack)) return false;
        if (write) write += offset + 4U;
        else {
            probex_store_le32(read + offset, word);
            read += offset + 4U;
        }
        words = left - 1U;
    }
    return true;
}

static inline __attribute__((always_inline)) bool swd_checked(unsigned request, uint32_t *value)
{
    uint8_t ack;
    if (accelerated && request <= 15U) {
        if (active != SWD || cancelled()) return false;
        if (!(GPIO->DIR[0] & PA6_BIT(PA6_DIO)) && !swd_turn(true, true)) return false;
        return fast_one(request, value);
    }
    if (!swd_packet(request, swd_header(request), value, &ack, 1)) return false;
    if (ack == SWD_ACK_WAIT) window_wait = true;
    return ack == SWD_ACK_OK;
}

static inline bool swd_end(bool ok)
{
    return clock_low() && ok && active == SWD && !probex_usb_protocol_reset_pending();
}

static FAST_CODE bool swd_drw(unsigned words, const uint8_t *write, uint8_t *read)
{
    const unsigned request = write ? DRW_W : DRW_R;
    const unsigned header = swd_header(request);
    if (accelerated) return fast_train(request, words, write, read);
    for (unsigned i = 0; i < words; ++i) {
        uint32_t word = write ? probex_load_le32(write + 4U * i) : 0;
        uint8_t ack;
        if (!swd_packet(request, header, &word, &ack, 1)) return false;
        if (ack == SWD_ACK_WAIT) window_wait = true;
        if (ack != SWD_ACK_OK) return false;
        if (!write) probex_store_le32(read + 4U * i, word);
    }
    return true;
}

bool probex_swd_window_word(uint8_t request, uint32_t *data, bool *wait)
{
    window_wait = false;
    bool ok = active == SWD && swd_end(swd_checked(request, data));
    *wait = window_wait;
    return ok;
}

bool probex_swd_mem_ap_burst(unsigned words, const uint8_t *write, uint8_t *read, bool *wait)
{
    *wait = false;
    window_wait = false;
    if (!words) return true;
    if (active != SWD || (!write && !read)) return false;
    bool ok = swd_end(swd_drw(words, write, read));
    *wait = window_wait;
    return ok;
}

bool probex_swd_mem_sequence_ready(void)
{
    return active == SWD && !probex_usb_protocol_reset_pending();
}

SCAN_RAM bool probex_swd_mem_sequence(uint8_t first, uint8_t last, uint32_t *a, uint32_t *b)
{
    if (!a || !b || active != SWD) return false;
    uint32_t ignored = 0;
    if ((first & 3U) == 3U && last == CTRL_R)
        return swd_end(swd_checked(first, &ignored) && swd_checked(RDBUFF_R, a) && swd_checked(CTRL_R, b));
    return swd_end(swd_checked(first, a) && swd_checked(last, b));
}

static bool valid_window(uint32_t address, unsigned words)
{
    return active == SWD && !(address & 3U) && words && words <= (1024U - (address & 1023U)) / 4U;
}

/* The first AP response is stale. Collect the preceding word during each
 * subsequent DRW, and drain the final word exactly once through RDBUFF. */
static SCAN_RAM bool swd_read_window(uint32_t address, unsigned words, uint8_t *read)
{
    uint32_t value;
    if (!swd_checked(TAR_W, &address) || !swd_checked(DRW_R, &value) ||
        (words > 1U && !swd_drw(words - 1U, NULL, read)) || !swd_checked(RDBUFF_R, &value)) return false;
    probex_store_le32(read + 4U * (words - 1U), value);
    return true;
}

/* Managed DAP scripts check each ACK and retain the original eight
 * idle clocks on raw transfers and ORUNDETECT error data phases. */
FAST_CODE bool pa6_swd_managed(uint8_t request, uint32_t *data, uint8_t *ack)
{
    bool ok = fast_packet(request, swd_header(request), data, ack, 1, 0);
    return clock_low() && ok && active == SWD && !cancelled();
}

/* One DFP memory primitive. Keep the four transfers together, with a
 * live interlock between packets and a distinct WAIT on the final status
 * read (no AP request to abort there). The caller checks both boundaries. */
static inline bool mem_step(unsigned request, uint32_t *word)
{
    return active == SWD && !cancelled() && probex_board_voltage_matched_for_debug() &&
           fast_one(request, word);
}

FAST_CODE bool pa6_swd_mem_word(uint32_t address, bool set_tar, bool read, uint32_t *value, bool *pending)
{
    uint32_t status;
    window_wait = false;
    *pending = false;
    if (!(GPIO->DIR[0] & PA6_BIT(PA6_DIO))) return false;
    if ((set_tar && !mem_step(TAR_W, &address)) ||
        !mem_step(read ? DRW_R : DRW_W, value) || !mem_step(RDBUFF_R, value)) {
        *pending = window_wait;
        return swd_end(false);
    }
    return swd_end(mem_step(CTRL_R, &status) && !(status & 0xb2U));
}

/* Every SWD posted read must be drained before a TAR write. Retire
 * CTRL/STAT once per complete group, never expose an unchecked group. */
FAST_CODE bool pa6_swd_regions(const pa6_region_t *runs, unsigned count, uint8_t *dst)
{
    if (active != SWD || !(GPIO->DIR[0] & PA6_BIT(PA6_DIO))) return false;
    uint32_t value;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t address = runs[i].address;
        unsigned words = runs[i].words;
        if (cancelled() || !fast_one(TAR_W, &address) || !fast_one(DRW_R, &value) ||
            (words > 1 && !fast_train(DRW_R, words - 1, NULL, dst)) ||
            !fast_one(RDBUFF_R, &value)) return swd_end(false);
        dst += 4 * words;
        __builtin_memcpy(dst - 4, &value, 4);
    }
    return swd_end(fast_one(CTRL_R, &value) && !(value & 0xb2U));
}

/* Called only with an open read batch. Split precisely at TAR wrap, never
 * coalesce noncontiguous/volatile regions or publish unchecked data. */
FAST_CODE bool pa6_swd_region(uint32_t address, unsigned words, uint8_t *dst)
{
    if (!words || !dst || active != SWD || !accelerated || (address & 3U) ||
        words - 1U > (UINT32_MAX - address) / 4U) return false;
    if (cancelled() || !(GPIO->DIR[0] & PA6_BIT(PA6_DIO))) return false;
    while (words) {
        unsigned span = 256U - ((address >> 2) & 255U);
        if (span > words) span = words;
        uint32_t value;
        if (cancelled() || !fast_one(TAR_W, &address) || !fast_one(DRW_R, &value) ||
            (span > 1 && !fast_train(DRW_R, span - 1, NULL, dst)) ||
            !fast_one(RDBUFF_R, &value)) return swd_end(false);
        probex_store_le32(dst + (span - 1) * 4U, value);
        address += span * 4U;
        dst += span * 4U;
        words -= span;
    }
    uint32_t status;
    return swd_end(fast_one(CTRL_R, &status) && !(status & 0xb2U));
}

/* Timestamp the issue, never catch up by shortening the next interval.
 * Only poll the shared USB flags again during a long wait. Mailbox IRQ
 * still masks MPIN and clears active immediately on cancellation. */
static inline __attribute__((always_inline)) bool sample_tick(enum link mode, uint32_t period,
                                                             uint64_t *stamp)
{
    const uint32_t previous = (uint32_t)*stamp;
    uint32_t delta;
    do {
        if (active != mode || cancelled()) return false;
        delta = CTIMER0->TC - previous;
        if (delta < period && period - delta <= 150U) {
            do {
                if (active != mode) return false;
                delta = CTIMER0->TC - previous;
            } while (delta < period);
        }
    } while (delta < period);
    *stamp += delta;
    return true;
}

/* Spread a byte into eight lanes with room for clock and mode. */
static inline unsigned spread8(unsigned v)
{
    v = (v | v << 8) & 0xf00fU;
    v = (v | v << 4) & 0xc30c3U;
    return (v | v << 2) & 0x249249U;
}

/* Single TAP, RTI -> Shift-DR -> Update-DR -> RTI. Five groups of
 * eight edges, TMS high at 0, 37 and 38. ACK starts at bit 3, data
 * at bit 6. Keep the last posted response for the normal DP drain. */
static inline __attribute__((always_inline)) uint64_t jtag_dr35(uint64_t request)
{
    pa6_gpio_fn *shift8 = kernel.jt;
    /* RDBUFF and DRW reads have identical DR bits. The current IR
     * selects which register is accessed. Preserve raw ACK for DPv1. */
    if (loaded != 5 || request == 7U) {
        uint64_t rx = kernel.jtag_drw(MPIN0, TDO_IN, request & 7U, request >> 3);
        return (uint32_t)rx | ((rx >> 32) << 3);
    }
    unsigned first = 4U | (spread8((request & 31U) << 3) << 1);
    unsigned last = (4U << 15) | (4U << 18) | (spread8((request >> 29) & 63U) << 1);
    unsigned a = shift8(MPIN0, TDO_IN, first, 8);
    unsigned b = shift8(MPIN0, TDO_IN, spread8((request >> 5) & 255U) << 1, 8);
    unsigned c = shift8(MPIN0, TDO_IN, spread8((request >> 13) & 255U) << 1, 8);
    unsigned d = shift8(MPIN0, TDO_IN, spread8((request >> 21) & 255U) << 1, 8);
    unsigned e = shift8(MPIN0, TDO_IN, last, 8);
    GPIO->B[0][PA6_CLK] = 0;
    return (a >> 3) | (b << 5) | (c << 13) | (d << 21) | ((uint64_t)(e & 63U) << 29);
}

/* Keep the same leading RTI clock as scan(false). Capture IDCODE at
 * clocks 4..35, then drive Update-DR and return to RTI. */
FAST_CODE bool pa6_jtag_idcode(uint64_t *id)
{
    if (active != ARM_JTAG || cancelled()) return false;
    pa6_gpio_fn *jt = kernel.jt;
    uint32_t v = jt(MPIN0, TDO_IN, 4U << 3, 8) >> 4;
    v |= jt(MPIN0, TDO_IN, 0, 8) << 4;
    v |= jt(MPIN0, TDO_IN, 0, 8) << 12;
    v |= jt(MPIN0, TDO_IN, 0, 8) << 20;
    v |= jt(MPIN0, TDO_IN, (4U << 9) | (4U << 12), 6) << 28;
    GPIO->B[0][PA6_CLK] = 0;
    *id = v;
    return active == ARM_JTAG && !cancelled();
}

/* Managed single TAP. All DP and AP operations, including TAR writes,
 * capture the previous ACK and data. Keep TDO before high-phase delay. */
FAST_CODE bool pa6_jtag_scan35(unsigned op, uint32_t value, uint64_t *rx)
{
    if (active != ARM_JTAG || cancelled()) return false;
    *rx = jtag_dr35(((uint64_t)value << 3) | op);
    return active == ARM_JTAG && !cancelled();
}

/* Same leading RTI and final Update-IR as the generic four-bit scan.
 * Bits 1,2,8,9 drive TMS high. Bits 5..8 carry the instruction. */
FAST_CODE bool pa6_jtag_ir4(unsigned ir)
{
    if (!accelerated || active != ARM_JTAG || cancelled()) return false;
    unsigned first = (4U << 3) | (4U << 6) | (spread8(ir & 7U) << 16);
    unsigned last = 4U | (4U << 3) | ((ir >> 2) & 2U);
    kernel.jt(MPIN0, TDO_IN, first, 8);
    kernel.jt(MPIN0, TDO_IN, last, 3);
    GPIO->B[0][PA6_CLK] = 0;
    return active == ARM_JTAG && !cancelled();
}

/* Little-endian PA6 reply SRAM permits unaligned words. Keep memcpy
 * semantics even for unaligned record offsets and avoid byte repacking. */
static inline void posted_sample(uint8_t *out, uint64_t stamp, unsigned index, uint32_t value)
{
    if (index) __builtin_memcpy(out - 4, &value, sizeof(value));
    __builtin_memcpy(out, &stamp, sizeof(stamp));
}

FAST_CODE bool pa6_jtag_samples(uint8_t *out, unsigned samples, uint32_t period, uint64_t stamp)
{
    if (!out || !samples || !accelerated || active != ARM_JTAG) return false;
    for (unsigned i = 0; i < samples; ++i) {
        if (!sample_tick(ARM_JTAG, i ? period : 0U, &stamp)) return false;
        uint64_t rx = kernel.jtag_drw(MPIN0, TDO_IN, 7U, 0);
        if ((uint32_t)rx != 2U) return false;
        posted_sample(out, stamp, i, rx >> 32);
        out += 12;
    }
    return active == ARM_JTAG && !cancelled();
}

/* Fixed TAR, AddrInc off. Record the issue time, not the response time.
 * The USB reply is the staging area. Only publish complete checked groups.
 * PERIODIC_DUMP bounds a batch to 250 ms nominal, below a CTIMER wrap. */
FAST_CODE bool pa6_swd_samples(uint8_t *out, unsigned samples, uint32_t period,
                               uint64_t start, unsigned *complete)
{
    if (!out || !complete || !samples || active != SWD || !accelerated) return false;
    if (!(GPIO->DIR[0] & PA6_BIT(PA6_DIO))) return false;
    uint64_t stamp = start;
    /* At high rates keep the complete short frame posted to avoid a
     * periodic RDBUFF/CTRL gap. On failure expose no unchecked prefix.
     * Long waits and slow links keep bounded 64-word checkpoints. */
    const unsigned limit = rate >= 8000000U && period <= 1500U ? samples : 64U;
    unsigned done = 0;
    while (done < samples) {
        const unsigned count = samples - done > limit ? limit : samples - done;
        uint32_t value, status;
        for (unsigned i = 0; i < count; i++) {
            if (!sample_tick(SWD, (done || i) ? period : 0U, &stamp) ||
                !fast_one(DRW_R, &value)) return swd_end(false);
            posted_sample(out, stamp, i, value);
            out += 12;
        }
        if (!fast_one(RDBUFF_R, &value) || !fast_one(CTRL_R, &status) ||
            (status & 0xb2U) || cancelled()) return swd_end(false);
        probex_store_le32(out - 4, value);
        done += count;
        *complete = done;
    }
    return swd_end(true);
}

bool probex_swd_rtt_read_burst(uint32_t address, unsigned words, uint8_t *read)
{
    window_wait = false;
    if (!read || !valid_window(address, words)) return false;
    return swd_end(swd_read_window(address, words, read));
}

bool probex_swd_write_window(uint32_t address, unsigned words, const uint8_t *write)
{
    window_wait = false;
    if (!write || !valid_window(address, words)) return false;
    /* The caller drains the last write after all TAR windows. */
    return swd_end(swd_checked(TAR_W, &address) && swd_drw(words, write, NULL));
}

SCAN_RAM bool probex_swd_transaction(probex_swd_transaction_t op, uint32_t prefix, unsigned words,
                                     const uint8_t *src, probex_swd_result_t *result)
{
    static uint32_t staged[PROBEX_SWD_TRANSACTION_WORDS];
    if (!result || !words || words > PROBEX_SWD_TRANSACTION_WORDS || active != SWD) return false;
    uint32_t discard, status = 0;
    bool ok;
    switch (op) {
    case PROBEX_SWD_SELECT_CSW:
        if (src || words != 1) return false;
        ok = swd_checked(SELECT_W, &prefix) && swd_checked(CSW_R, &discard) && swd_checked(RDBUFF_R, staged);
        break;
    case PROBEX_SWD_REG_POLL:
        if (src || words != 1) return false;
        ok = swd_checked(BD1_W, &prefix) && swd_checked(BD0_R, &discard) &&
             swd_checked(RDBUFF_R, staged) && swd_checked(CTRL_R, &status);
        break;
    case PROBEX_SWD_MEMORY:
        if (!valid_window(prefix, words)) return false;
        ok = src ? swd_checked(TAR_W, &prefix) && swd_drw(words, src, NULL) && swd_checked(RDBUFF_R, &discard)
                 : swd_read_window(prefix, words, (uint8_t *)staged);
        ok = ok && swd_checked(CTRL_R, &status);
        break;
    default: return false;
    }
    if (!swd_end(ok)) return false;
    result->data = src ? NULL : staged;
    result->status = status;
    return true;
}

static SCAN_RAM bool jtag_ready(uint32_t hz)
{
    return (active == JTAG || active == ARM_JTAG) && hz == rate && !cancelled();
}


static inline unsigned fast_field(unsigned word, unsigned n, bool last)
{
    unsigned rx = 0;
    for (unsigned i = 0; i < n; i += 8) {
        unsigned count = n-i > 8 ? 8 : n-i;
        unsigned lanes = spread8((word >> i) & 255) << 1;
        if (last && i + count == n) lanes |= 4U << (3*(count-1));
        rx |= kernel.jt(MPIN0, TDO_IN, lanes, count) << i;
    }
    return rx;
}

static SCAN_RAM bool fast_shift(const uint8_t *src, unsigned fill, uint8_t *tdo, size_t bits, bool raw)
{
    while (bits) {
        if (active == OFF) return false;
        unsigned count = bits > 8 ? 8 : bits;
        unsigned lanes;
        if (raw && src) {
            unsigned pair = *src++;
            if (count > 4) pair |= (unsigned)*src++ << 8;
            lanes = 0;
            for (unsigned k = 0; k < 8; ++k)
                lanes |= ((pair >> (k*2)) & 3U) << (3*k+1);
        } else {
            lanes = (src ? spread8(*src++) << 1 : (fill & 1) * 0x492492U) |
                    ((fill >> 1) & 1U) * 0x924924U;
        }
        unsigned rx = kernel.jt(MPIN0, TDO_IN, lanes, count);
        if (tdo) *tdo++ = rx;
        bits -= count;
    }
    GPIO->B[0][PA6_CLK] = 0;
    return jtag_ready(rate);
}

/* ProbeX packs TDI first, TMS second. A single left shift maps the
 * two-bit symbol directly onto P0_1 and P0_2. */
static SCAN_RAM bool shift(const uint8_t *cycles, unsigned fill, uint8_t *tdo, size_t bits, uint32_t hz)
{
    if (!bits || !jtag_ready(hz)) return false;
    if (accelerated) return fast_shift(cycles, fill, tdo, bits, true);
    uint32_t half = half_period;
    unsigned symbols = fill, samples = 0;
    for (size_t i = 0; i < bits; ++i) {
        if (active == OFF) return false;
        if (cycles && !(i & 3U)) symbols = *cycles++;
        uint32_t edge;
        unsigned pins = rise((symbols & 3U) << 1, half, tdo != NULL, &edge);
        if (cycles) symbols >>= 2;
        samples |= ((pins >> PA6_TDO) & 1U) << (i & 7U);
        if ((i & 7U) == 7U || i + 1 == bits) {
            if (tdo) *tdo++ = (uint8_t)samples;
            samples = 0;
        }
        hold(edge, half);
    }
    GPIO->B[0][PA6_CLK] = 0;
    return jtag_ready(hz);
}

bool probex_board_jtag_execute(const uint8_t *cycles, uint8_t *tdo, size_t bits, uint32_t half, uint32_t hz)
{
    (void)half;
    return cycles && shift(cycles, 0, tdo, bits, hz);
}

bool probex_board_jtag_repeat(bool tms, bool tdi, size_t count, uint32_t half, uint32_t hz)
{
    (void)half;
    return shift(NULL, (tms << 1) | tdi, NULL, count, hz);
}

bool probex_board_jtag_clock_sample(bool tms, bool tdi, uint32_t half, uint32_t hz, bool *tdo)
{
    (void)half;
    uint8_t bit;
    if (!shift(NULL, (tms << 1) | tdi, &bit, 1, hz)) return false;
    if (tdo) *tdo = bit != 0;
    return true;
}

/* A sequence record supplies one TMS level and already-packed TDI.
 * Write TDO bytes directly to the reply, including a zero-padded tail. */
SCAN_RAM bool probex_board_jtag_sequence(const uint8_t *tdi, uint8_t *tdo, size_t bits, bool tms, uint32_t hz)
{
    if (!bits || !jtag_ready(hz)) return false;
    if (accelerated) return fast_shift(tdi, tms << 1, tdo, bits, false);
    const unsigned half = half_period;
    const unsigned level = (unsigned)tms << PA6_DIO;
    while (bits) {
        unsigned n = bits > 8 ? 8 : bits;
        unsigned tx = tdi ? *tdi++ : 0, rx = 0;
        for (unsigned i = 0; i < n; ++i) {
            if (active == OFF) return false;
            uint32_t edge;
            unsigned pins = rise(level | ((tx & 1U) << PA6_TDI), half, tdo != NULL, &edge);
            tx >>= 1;
            rx |= ((pins >> PA6_TDO) & 1U) << i;
            hold(edge, half);
        }
        if (tdo) *tdo++ = (uint8_t)rx;
        bits -= n;
    }
    GPIO->B[0][PA6_CLK] = 0;
    return jtag_ready(hz);
}

/* Shift a single field, LSB first. No 64-bit shifts inside the bit loop.
 * The final bit of the last field enters Exit1 on the same rising edge. */
static inline __attribute__((always_inline)) uint32_t jtag_field(unsigned half, uint32_t tx,
    unsigned bits, bool last, bool capture)
{
    if (accelerated) {
        uint32_t sampled = fast_field(tx, bits, last);
        return capture ? sampled : 0;
    }
    uint32_t rx = 0;
    for (unsigned i = 0; i < bits; ++i) {
        if (active == OFF) break;
        unsigned levels = ((tx & 1U) << PA6_TDI) | ((last && i + 1 == bits) ? PA6_BIT(PA6_DIO) : 0U);
        uint32_t edge;
        unsigned pins = rise(levels, half, capture, &edge);
        tx >>= 1;
        rx |= ((pins >> PA6_TDO) & 1U) << i;
        hold(edge, half);
    }
    return rx;
}

static inline __attribute__((always_inline)) bool tap_finish(unsigned half, unsigned idle)
{
    /* Exit1 -> Update -> RTI. GPIO MASK blocks writes after emergency stop. */
    clock_bit(4, half, false);
    clock_bit(0, half, false);
    while (idle--) {
        if (active == OFF) return false;
        clock_bit(0, half, false);
    }
    GPIO->B[0][PA6_CLK] = 0;
    return jtag_ready(rate);
}

bool probex_arm_jtag_fast_ir_available(void) { return active == ARM_JTAG; }

SCAN_RAM bool probex_arm_jtag_fast_ir(unsigned ir)
{
    if (active != ARM_JTAG || !jtag_ready(rate) || (ir != 0xa && ir != 0xb)) return false;
    /* Match the generic leading idle, then Select-DR, Select-IR, Capture-IR,
     * Shift-IR. This geometry has a four-bit DP followed by five BYPASS bits. */
    unsigned half = half_period;
    clock_bit(0, half, false);
    clock_bit(4, half, false);
    clock_bit(4, half, false);
    clock_bit(0, half, false);
    clock_bit(0, half, false);
    jtag_field(half, ir | 0x1f0U, 9, true, false);
    return tap_finish(half, 0);
}

enum capture { STATUS_ONLY, STATUS_DATA, FULL_DR };

enum { DR_BATCH = 8 };


typedef uint64_t rv_read_fn(volatile uint32_t *, volatile uint8_t *, unsigned, unsigned);
static inline rv_read_fn *rv_reader(void)
{
    extern const uint32_t pa6_rv_read_offset;
    return (rv_read_fn *)((uintptr_t)(rate_slot + pa6_rv_read_offset) | 1U);
}

static inline unsigned rv_read_symbols(unsigned address, unsigned op)
{
    return (op << 31) | (4U << 18) | (spread8(address) << 1);
}

/* TMS rises on clocks 0, 43 and 44. Keep the original idle count,
 * including for posted reads and the final NOP. */
static SCAN_RAM uint64_t rv_scan41(uint64_t request, unsigned idle)
{
    uint32_t lanes[6];
    unsigned op = request & 3U;
    if (loaded == 5 && op <= 1 && !(uint32_t)(request >> 2))
        return rv_reader()(MPIN0, TDO_IN, idle, rv_read_symbols((request >> 34) & 127U, op));

    uint64_t tx = request << 3;
    for (unsigned i = 0; i < 6; ++i) {
        lanes[i] = spread8(tx & 255U) << 1;
        tx >>= 8;
    }
    lanes[0] |= 4;
    lanes[5] |= (4U << 9) | (4U << 12);
    rv_frame(MPIN0, TDO_IN, lanes, idle);
    uint64_t rx;
    __builtin_memcpy(&rx, lanes, sizeof(rx));
    return (rx >> 3) & ((1ULL << 41) - 1);
}

/* RTI -> Shift-DR. Arm uses ACK[3], DATA[32], optional BYPASS.
 * DMI uses OP[2], DATA[32], ADDRESS[7]. The fixed RV kernel captures the entire
 * response even when the caller only needs status. */
static SCAN_RAM bool scan_dr(unsigned width, uint64_t request, unsigned idle,
                             enum capture capture, uint64_t *response)
{
    if (!jtag_ready(rate)) return false;
    /* Scalar setup, protected replies and final drain share the same
     * 30 MHz timing as the burst. Ignore padding in the sixth TX byte. */
    if (width == 41 && loaded == 5 && rv_frame && active == JTAG && idle <= 32) {
        uint64_t rx = rv_scan41(request & ((1ULL << 41) - 1), idle);
        *response = capture == STATUS_ONLY ? rx & 3U :
                    capture == STATUS_DATA ? rx & ((1ULL << 34) - 1) : rx;
        return jtag_ready(rate);
    }
    if (accelerated && width == 35 && !idle) {
        uint64_t rx = jtag_dr35(request);
        *response = capture == STATUS_ONLY ? rx & 7U : rx;
        return jtag_ready(rate);
    }
    const unsigned prefix = width == 41 ? 2U : 3U;
    const unsigned suffix = width - prefix - 32U;
    const unsigned half = half_period;
    clock_bit(4, half, false);
    clock_bit(0, half, false);
    clock_bit(0, half, false);
    unsigned status = jtag_field(half, request, prefix, false, true);
    uint32_t word = jtag_field(half, request >> prefix, 32, !suffix, capture != STATUS_ONLY);
    unsigned tail = jtag_field(half, request >> (prefix + 32U), suffix, true, capture == FULL_DR);
    if (!tap_finish(half, idle)) return false;
    *response = status | ((uint64_t)word << prefix) | ((uint64_t)tail << (prefix + 32U));
    return true;
}

/* In-place requests and responses. Return only the acknowledged prefix.
 * Incomplete transport has a distinct code from any successful response.
 * The first failed scan is fully shifted, subsequent scans stay unissued. */
static SCAN_RAM unsigned scan_frames(unsigned width, uint64_t *frames, unsigned count,
                                      unsigned capture_mask, bool full, unsigned idle, uint8_t *ack)
{
    const bool dmi = width == 41;
    const bool dp_v1 = !dmi && arm_jtag_uses_protocol_v1();
    const unsigned success = dmi ? 0U : dp_v1 ? 4U : 2U;
    const unsigned failure = dmi ? 4U : 0U;
    *ack = failure;
    if (!count || count > DR_BATCH || active != (dmi ? JTAG : ARM_JTAG) || !jtag_ready(rate))
        return 0;
    if (dmi && rv_frame && idle <= 32) {
        for (unsigned i = 0; i < count; ++i) {
            uint64_t rx = rv_scan41(frames[i], idle);
            if (!jtag_ready(rate)) {
                *ack = failure;
                return i;
            }
            *ack = rx & 3U;
            if (*ack) return i;
            frames[i] = rx;
        }
        return count;
    }
    for (unsigned i = 0; i < count; ++i) {
        enum capture mode = !(capture_mask & (1U << i)) ? STATUS_ONLY : full ? FULL_DR : STATUS_DATA;
        if (!scan_dr(width, frames[i], idle, mode, &frames[i])) {
            *ack = failure;
            return i;
        }
        *ack = frames[i] & (dmi ? 3U : 7U);
        if (*ack != success) return i;
    }
    return count;
}

static inline uint64_t dmi_frame(unsigned address, unsigned op, uint32_t data)
{
    return (uint64_t)address << 34 | (uint64_t)data << 2 | op;
}

bool probex_board_jtag_scan_dr_41_idle(const uint8_t tdi[6], uint8_t tdo[6], uint32_t idle,
                                      uint32_t half, uint32_t hz)
{
    (void)half;
    if (!tdi || !tdo || active != JTAG || hz != rate) return false;
    uint64_t req = 0, rx;
    memcpy(&req, tdi, 6);
    if (!scan_dr(41, req, idle, FULL_DR, &rx)) return false;
    memcpy(tdo, &rx, 6);
    return true;
}

static SCAN_RAM uint64_t scan_dmi_data(uint32_t low, uint32_t high, uint32_t idle)
{
    uint64_t rx;
    if (active != JTAG || !scan_dr(41, (uint64_t)high << 32 | low, idle, STATUS_DATA, &rx)) return 0;
    return jtag_dmi_pack_data(rx);
}

static SCAN_RAM uint32_t scan_dmi_status(uint32_t low, uint32_t high, uint32_t idle)
{
    uint64_t rx;
    if (active != JTAG || !scan_dr(41, (uint64_t)high << 32 | low, idle, STATUS_ONLY, &rx)) return 0;
    return 4U | (unsigned)rx;
}

static bool dmi_status_bytes(const uint8_t tdi[6], uint8_t *status, uint32_t idle)
{
    if (!tdi || !status) return false;
    uint32_t result = scan_dmi_status(probex_load_le32(tdi), probex_load_le16(tdi + 4), idle);
    *status = result & 3U;
    return result != 0;
}

SCAN_RAM uint32_t probex_wire_jtag_dmi_status_word(const uint8_t *data, uint32_t high, uint32_t idle)
{
    uint32_t value = probex_load_le32(data);
    return scan_dmi_status((value << 2) | 2U, high | (value >> 30), idle);
}

/* DTM owns priming and draining. Return the accepted prefix even on a
 * failed scan, so no caller needs to replay an ambiguous write. */
SCAN_RAM uint64_t probex_wire_jtag_sba_burst(const uint8_t *write, uint8_t *read, size_t count,
    uint32_t high, uint32_t idle, const debug_transport_dmi_stream_t *stream,
    const _Atomic uint32_t *generation, uint32_t epoch)
{
    if (!stream || (!write && !read)) return 4ULL << 32;
    if (!write && high == 0xf0 && !generation && loaded == 5 && rv_frame &&
        idle <= 32 && active == JTAG) {
        extern const uint32_t pa6_rv_sba_offset;
        _Static_assert(JTAG == 2 && sizeof(probex_usb_reset_flag_t) == 1, "rv5_sba guards");
        typedef unsigned burst_fn(volatile uint32_t *, volatile uint8_t *, uint8_t *, unsigned,
                                  const probex_usb_reset_flag_t *, const probex_usb_reset_flag_t *,
                                  const volatile enum link *);
        burst_fn *scan = (burst_fn *)((uintptr_t)(rate_slot + pa6_rv_sba_offset) | 1U);
        for (size_t i = 0; i < count;) {
            if (cancelled() || active != JTAG || !debug_transport_dmi_stream_bound_guard_fast_inline(stream))
                return (4ULL << 32) | i;
            unsigned n = count - i > DR_BATCH ? DR_BATCH : count - i;
            unsigned rc = scan(MPIN0, TDO_IN, read + 4U * i, (idle << 8) | n,
                               reset_guard.requested, reset_guard.rx_overflow, &active);
            i += n - (rc & 255U);
            if (rc) return ((uint64_t)(rc >> 8) << 32) | i;
            if (!(i & 63U)) probex_watchdog_progress();
        }
        return count;
    }
    for (size_t i = 0; i < count;) {
        /* A caller-owned generation can change without an IRQ. Keep its
         * per-frame guard. USB reset always interrupts the engine itself. */
        if (!debug_transport_dmi_stream_bound_guard_fast_inline(stream) ||
            (generation && atomic_load_explicit(generation, memory_order_acquire) != epoch))
            return (4ULL << 32) | i;
        unsigned n = generation ? 1U : (count - i > DR_BATCH ? DR_BATCH : count - i);
        uint64_t frames[DR_BATCH];
        for (unsigned j = 0; j < n; ++j) {
            uint64_t op = write ? ((uint64_t)probex_load_le32(write + 4U * (i + j)) << 2) | 2U : 1U;
            frames[j] = ((uint64_t)high << 32) | op;
        }
        uint8_t ack;
        unsigned ok = scan_frames(41, frames, n, write ? 0 : UINT32_MAX, false, idle, &ack);
        if (!write)
            for (unsigned j = 0; j < ok; ++j)
                probex_store_le32(read + 4U * (i + j), frames[j] >> 2);
        i += ok;
        if (ok != n) return ((uint64_t)ack << 32) | i;
        if ((i & 63U) == 0) probex_watchdog_progress();
    }
    return count;
}

/* A priming response does not belong to this job. A failed prime or
 * interrupted scan invalidates the stream. After issue, return the first
 * failing request's status and never expose an unexecuted response. */
static SCAN_RAM bool dmi_job(const debug_transport_dmi_stream_t *stream,
    const uint32_t *low, const uint32_t *high, unsigned count, uint32_t idle, uint64_t *responses)
{
    if (!count || count > 4 || !debug_transport_dmi_stream_bound_guard_fast_inline(stream))
        return false;
    /* Consume the posted responses directly. Frame zero is the prime,
     * frame count is a NOP. Never issue a successor after failed ACK. */
    if (active == JTAG && rv_frame && idle <= 32 && !cancelled()) {
        for (unsigned i = 0; i <= count; ++i) {
            uint64_t tx = i == count ? 0 : ((uint64_t)high[i] << 32) | low[i];
            uint64_t rx = rv_scan41(tx, idle);
            if (cancelled() || active != JTAG) return false;
            if (i) responses[i - 1] = rx;
            if (rx & 3U) return i != 0;
        }
        return true;
    }
    uint64_t frames[DR_BATCH];
    for (unsigned i = 0; i < count; ++i)
        frames[i] = (uint64_t)high[i] << 32 | low[i];
    frames[count] = 0; /* NOP drains the last request */
    uint8_t ack;
    unsigned ok = scan_frames(41, frames, count + 1, ~1U, true, idle, &ack);
    if (!ok || ack > 3U) return false;
    for (unsigned i = 1; i < ok; ++i) responses[i - 1] = frames[i];
    if (ack) responses[ok - 1] = ack;
    return true;
}

/* DATA0 or DATA3 triggers autoexec. The first ABSTRACTCS request
 * captures the last DATA word. A NOP obtains its status without issuing
 * another trigger. Only a checked group may reach the caller's buffer. */
SCAN_RAM bool probex_board_jtag_progbuf_batch(const uint8_t *write, uint8_t *read, unsigned count,
    unsigned group_words, unsigned idle, unsigned limit, unsigned *completed, uint8_t *dmi_status,
    uint32_t *abstractcs, unsigned *polls)
{
    if (!!write == !!read || !count || (group_words != 1 && group_words != 4) ||
        count % group_words || !limit || !completed || !dmi_status || !abstractcs || !polls)
        return false;
    *completed = *abstractcs = *polls = *dmi_status = 0;
    uint64_t frames[DR_BATCH];
    const unsigned n = group_words + 2;
    const unsigned capture = read ? ~1U : 1U << (n - 1);
    const bool fast = read && group_words == 4 && loaded == 5 && rv_frame &&
                      active == JTAG && idle <= 32;
    unsigned delay = 0;
    const unsigned symbols[] = {rv_read_symbols(4, 1), rv_read_symbols(5, 1),
        rv_read_symbols(6, 1), rv_read_symbols(7, 1), rv_read_symbols(0x16, 1), rv_read_symbols(0, 0)};
    while (*completed < count) {
        if (fast) {
            rv_read_fn *scan = rv_reader();
            if (!jtag_ready(rate)) return false;
            for (unsigned j = 0; j < 6; ++j) {
                uint64_t rx = scan(MPIN0, TDO_IN, idle + (j == 3 ? delay : 0), symbols[j]);
                if (active != JTAG || cancelled()) return false;
                *dmi_status = rx & 3U;
                if (*dmi_status) return true;
                frames[j] = rx;
            }
            /* Additional TCK only after DATA3. Learn within this batch,
             * never use a delay as evidence that the command completed. */
            if (((frames[5] >> 2) & (1U << 12)) && delay < 384U) delay += 16U;
        } else
        {
            for (unsigned i = 0; i < group_words; ++i) {
                uint32_t data = write ? probex_load_le32(write + 4U * (*completed + i)) : 0;
                frames[i] = dmi_frame(4U + i, write ? 2 : 1, data);
            }
            frames[group_words] = dmi_frame(0x16, 1, 0);
            frames[group_words + 1] = 0;
            if (scan_frames(41, frames, n, capture, false, idle, dmi_status) != n)
                return *dmi_status <= 3U;
        }
        ++*polls;
        *abstractcs = frames[n - 1] >> 2;
        for (unsigned remaining = limit; *abstractcs & (1U << 12); --remaining) {
            if (remaining == 1) return true;
            probex_watchdog_progress();
            uint64_t poll[] = {dmi_frame(0x16, 1, 0), 0};
            if (scan_frames(41, poll, 2, 2U, false, idle, dmi_status) != 2)
                return *dmi_status <= 3U;
            ++*polls;
            *abstractcs = poll[1] >> 2;
        }
        if (*abstractcs & (7U << 8)) return true;
        if (read)
            for (unsigned i = 0; i < group_words; ++i)
                probex_store_le32(read + 4U * (*completed + i), frames[i + 1] >> 2);
        *completed += group_words;
        if (!(*completed & 63U)) probex_watchdog_progress();
    }
    return true;
}

bool probex_board_jtag_bind_dmi_stream_backend(uint32_t hz, jtag_dmi_stream_backend_t *backend)
{
    if (!backend || active != JTAG || !jtag_ready(hz)) return false;
    *backend = (jtag_dmi_stream_backend_t){
        .scan_data = jtag_gpio_scan_dr_41_idle,
        .scan_status = dmi_status_bytes,
        .scan_data_packed = scan_dmi_data,
        .scan_status_packed = scan_dmi_status,
        .scan_status_packed_word = probex_wire_jtag_dmi_status_word,
        .burst = probex_wire_jtag_sba_burst,
        .small_job = dmi_job,
        .periodic_batch = probex_wire_jtag_periodic_batch,
    };
    return true;
}

bool probex_arm_jtag_scan(uint64_t request, bool bypass, bool capture, uint64_t *response)
{
    return response && active == ARM_JTAG &&
           scan_dr(35 + bypass, request, 0, capture ? STATUS_DATA : STATUS_ONLY, response);
}

SCAN_RAM unsigned probex_wire_arm_jtag_mem_batch(bool bypass, unsigned words, const uint8_t *write,
                                                uint8_t *read, unsigned idle, uint8_t *ack)
{
    if (!ack) return 0;
    *ack = 0;
    for (unsigned i = 0; i < words;) {
        uint64_t frames[DR_BATCH];
        unsigned n = words - i > DR_BATCH ? DR_BATCH : words - i;
        for (unsigned j = 0; j < n; ++j)
            frames[j] = write ? ((uint64_t)probex_load_le32(write + 4U * (i + j)) << 3) | 6U : 7U;
        /* Only the first response of the whole run belongs to TAR. */
        unsigned capture = !write && read ? (UINT32_MAX << (i == 0)) : 0;
        unsigned ok = scan_frames(35 + bypass, frames, n, capture, false, idle, ack);
        if (capture)
            for (unsigned j = (i == 0); j < ok; ++j)
                probex_store_le32(read + 4U * (i + j - 1U), frames[j] >> 3);
        i += ok;
        if (ok != n) return i;
    }
    return words;
}

/* Preserve the fixed-address API's completion timestamps. After the
 * initial trigger each READ + next trigger captures one complete word.
 * Only READ remains at the end, no extra bus access beyond count. */
static SCAN_RAM uint32_t sample_fixed(const debug_transport_dmi_stream_t *stream, uint32_t address,
    uint8_t width, uint8_t *records, uint32_t stride, uint16_t count, unsigned idle)
{
    const uint64_t trigger = dmi_frame(0x39, 2, address);
    uint64_t prime = trigger;
    uint8_t ack;
    if (!debug_transport_dmi_stream_bound_guard_fast_inline(stream)) return 1U << 16;
    if (!scan_frames(41, &prime, 1, 0, false, idle, &ack))
        return ack > 3 ? 1U << 16 : (uint32_t)ack << 18;
    for (unsigned i = 0; i < count; ++i, records += stride) {
        if (!debug_transport_dmi_stream_bound_guard_fast_inline(stream))
            return (1U << 16) | i;
        uint64_t pair[] = {dmi_frame(0x3c, 1, 0), trigger};
        unsigned n = i + 1U == count ? 1 : 2;
        unsigned ok = scan_frames(41, pair, n, 2, false, idle, &ack);
        if (ok != n) {
            if (ack > 3) return (1U << 16) | i;
            return ((uint32_t)ack << 18) | (ok ? i + 1U : (1U << 17) | i);
        }
        if (n == 2) {
            probex_store_le64(records, probex_pal_cycles_now());
            debug_dmi_sample_store(records + 8, width, pair[1] >> 2);
        }
        if ((i & 63U) == 63U) probex_watchdog_progress();
    }
    return count;
}

/* One common access width per plan. Never combine frames across a
 * timestamp. Each address returns the preceding SBDATA0, including at
 * record boundaries. Leave the final response for the DTM drain. */
SCAN_RAM uint32_t probex_wire_jtag_periodic_batch(const debug_transport_dmi_stream_t *stream,
    const debug_dmi_sample_region_t *regions, uint8_t region_count, uint16_t words, uint8_t width,
    uint8_t *records, uint32_t stride, uint16_t count, uint32_t idle, uint32_t period, bool *late)
{
    if (!stream || !regions || !records || !count || !words ||
        (width != 1 && width != 2 && width != 4) || stride < 8U + words * width ||
        (uint32_t)count * words > UINT16_MAX) return UINT32_MAX;
    unsigned total = 0;
    for (unsigned r = 0; r < region_count; ++r) {
        if (!regions[r].words || (regions[r].address & (width - 1U)) ||
            regions[r].address > UINT32_MAX - (regions[r].words * width - 1U))
            return UINT32_MAX;
        total += regions[r].words;
    }
    if (total != words) return UINT32_MAX;
    if (stream->pacing && stream->pacing->stamp_on_completion) {
        if (period || words != 1) return UINT32_MAX;
        return sample_fixed(stream, regions[0].address, width, records, stride, count, idle);
    }
    uint64_t due = 0;
    debug_dmi_pacing_t local = {.next_due = &due, .sample_count = &count, .late = late, .period = period};
    const debug_dmi_pacing_t *pacing = period ? (stream->pacing ? stream->pacing : &local) : NULL;
    /* Rewinding saves words-1 scans per set, but mode changes and
     * readbacks cost seven plus at most three upper-address writes. */
    if (region_count == 1 && width == 4 && (words - 1U) * count > 10U && pacing != &local) {
        uint32_t result = debug_dmi_sample_contiguous(stream, regions[0].address, words, records,
                                                      stride, count, idle, NULL);
        if (result != UINT32_MAX) return result;
    }
    unsigned done = 0;
    uint8_t *previous = NULL;
    for (unsigned i = 0; i < count; ++i, records += stride) {
        int start = debug_dmi_sample_start(pacing, i, records);
        if (start < 0) return (1U << 16) | done;
        if (!start) break;
        uint8_t *out = records + 8;
        unsigned r = 0, offset = 0;
        for (unsigned left = words; left;) {
            unsigned n = left > DR_BATCH / 2 ? DR_BATCH / 2 : left;
            uint64_t frames[DR_BATCH];
            for (unsigned j = 0; j < n; ++j) {
                uint32_t address = regions[r].address + offset * width;
                frames[2 * j] = dmi_frame(0x39, 2, address);
                frames[2 * j + 1] = dmi_frame(0x3c, 1, 0);
                if (++offset == regions[r].words) {
                    ++r;
                    offset = 0;
                }
            }
            if (!debug_transport_dmi_stream_bound_guard_fast_inline(stream))
                return (1U << 16) | done;
            uint8_t ack;
            unsigned ok = scan_frames(41, frames, 2 * n, previous ? 0x55U : 0x54U, false, idle, &ack);
            for (unsigned j = 0; j < ok / 2; ++j) {
                if (previous) debug_dmi_sample_store(previous, width, frames[2 * j] >> 2);
                previous = out;
                out += width;
                if ((++done & 63U) == 0) probex_watchdog_progress();
            }
            if (ok != 2 * n) {
                if (ack > 3) return (1U << 16) | done;
                return ((ok & 1U) << 17) | ((unsigned)ack << 18) | done;
            }
            left -= n;
        }
    }
    return done;
}
