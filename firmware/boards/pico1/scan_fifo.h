// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "hardware/pio.h"
#include "probex_usb.h"
#include <string.h>

enum { MODE = 3, CLK = 4, SM = 0 };
// Unified PIO sampling thresholds for all Pico 1 scan engines:
// - <= SAMPLE_EARLY_MAX_HZ: rising-edge early sample (SWD, cJTAG OScan1, WCH RVSWD).
// - >  SAMPLE_EARLY_MAX_HZ: delayed sample (1 SM cycle after rising edge for SWD/JTAG/OScan1/RVSWD),
//   with input_sync_bypass above 15 MHz (2-cycle GPIO synchronizer skipped).
// - >= SAMPLE_LATE_MIN_HZ: 5 SM cycles/bit falling-edge late sample (ARM JTAG, cJTAG OScan1 late, WCH RVSWD late).
// At 125 MHz (vs 150 MHz on Pico 2), 7-8 MHz delayed sampling (+15..+24 ns) lands on
// target SWDIO transition edges; keep early rising-edge sampling through 8 MHz.
enum { SAMPLE_EARLY_MAX_HZ = 8000000U, SAMPLE_LATE_MIN_HZ = 25000000U };

void pico1_claim_pio1(void);
void pico1_cjtag_disconnect(void);
void pico1_cjtag_unload(void);
void pico1_wch_disconnect(void);
void pico1_wch_unload(void);

/* Pure-integer rounded clock divider: clkdiv = cpu_hz / (sm_cycles * hz). */
static inline void pico1_set_clkdiv(pio_sm_config *cfg, uint32_t cpu_hz, uint32_t sm_cycles, uint32_t hz)
{
    uint64_t num = (uint64_t)cpu_hz * 256u;
    uint32_t den = sm_cycles * hz;
    uint32_t div256 = (uint32_t)((num + den / 2u) / den);
    uint16_t div_int = (uint16_t)(div256 >> 8);
    uint8_t div_frac = (uint8_t)(div256 & 255u);
    sm_config_set_clkdiv_int_frac(cfg, div_int, div_frac);
}

/* Pipeline complete groups without waiting for a round trip per FIFO word.
 * Limit outstanding responses to four so that RX can never block TX. */
static inline __attribute__((always_inline)) bool scan_fifo(PIO pio, const uint8_t *cycles,
    uint32_t fill, uint32_t invert, uint8_t *tdo, size_t bits, bool (*running)(void))
{
    while (bits) {
        unsigned n = bits > 65536 ? 65536 : bits;
        unsigned groups = (n + 15) / 16;
        pio_sm_put_blocking(pio, SM, ((n - 1) << 16) | (n & 15));
        /* Prime four groups, then replenish TX as soon as RX has space.
         * Only the last group can require a short copy or a partial push. */
        for (unsigned sent = 0; sent < groups; ++sent) {
            if (cycles) {
                unsigned left = n - sent * 16;
                if (left >= 16) {
                    memcpy(&fill, cycles, 4);
                    cycles += 4;
                } else {
                    memcpy(&fill, cycles, (left + 3) / 4);
                }
            }
            pio_sm_put_blocking(pio, SM, fill ^ invert);
            if (sent < 3) continue;
            uint32_t result = pio_sm_get_blocking(pio, SM);
            if (tdo) {
                *tdo++ = (uint8_t)(result >> 16);
                *tdo++ = (uint8_t)(result >> 24);
            }
            /* A USB reset disconnects the pads immediately in the ISR. */
            if (!running() || ((sent & 15) == 15 && probex_usb_protocol_reset_pending())) {
                pio_sm_set_enabled(pio, SM, false);
                return false;
            }
        }
        for (unsigned left = groups < 3 ? groups : 3; left; --left) {
            unsigned width = left == 1 && (n & 15) ? (n & 15) : 16;
            uint32_t result = pio_sm_get_blocking(pio, SM) >> (32 - width);
            if (tdo) {
                *tdo++ = (uint8_t)result;
                if (width > 8) *tdo++ = (uint8_t)(result >> 8);
            }
        }
        if (!running() || probex_usb_protocol_reset_pending()) return false;
        bits -= n;
    }
    return true;
}
