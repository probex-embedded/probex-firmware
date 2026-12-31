/* SPDX-License-Identifier: BSD-3-Clause */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "wch_rvswd.h"
#include "wch_sdi.h"

typedef struct {
    uint32_t cpbr;
    uint32_t chip_id;
    uint32_t dmstatus;
    uint8_t ack;
    bool corrupt_parity;
    unsigned frames;
    bool stopped;
} mock_wire_t;

static mock_wire_t g_wire;

probex_status_t probex_wch_rvswd_start(uint32_t clock_hz, bool narrow_reply)
{
    (void)clock_hz;
    (void)narrow_reply;
    g_wire.stopped = false;
    return PROBER_STATUS_OK;
}

void probex_wch_rvswd_stop(void)
{
    g_wire.stopped = true;
}

probex_status_t probex_wch_rvswd_data1_triple(uint32_t data[2], bool write, bool allow_pullup_ack,
                                              uint32_t *abstractcs)
{
    (void)data;
    (void)write;
    (void)allow_pullup_ack;
    (void)abstractcs;
    return PROBER_STATUS_UNAVAILABLE;
}

probex_status_t probex_wch_rvswd_run(const uint8_t *symbols, unsigned clocks, bool stop,
                                     const uint32_t *write_payload, wch_rvswd_capture_t *capture)
{
    (void)clocks;
    (void)stop;
    ++g_wire.frames;
    uint8_t header = 0U;
    for (unsigned i = 0U; i < 8U; ++i)
        header = (uint8_t)((header << 1U) | (symbols[i] & 1U));
    const uint8_t addr = (uint8_t)(header >> 1U);
    const bool write = (header & 1U) != 0U;

    uint32_t payload = 0U;
    if (write) {
        assert(write_payload != NULL);
        payload = *write_payload;
    } else if (addr == 0x7cU) {
        payload = g_wire.cpbr;
    } else if (addr == 0x7fU) {
        payload = g_wire.chip_id;
    } else if (addr == 0x11U) {
        payload = g_wire.dmstatus;
    } else if (addr == 0x04U || addr == 0x05U) {
        payload = 0xa5a50000U | addr;
    } else if (addr == 0x16U) {
        payload = 0x08000002U;
    }

    const unsigned parity = ((unsigned)__builtin_parity(payload)) ^ (g_wire.corrupt_parity ? 1U : 0U);
    capture->payload = payload;
    capture->tail = (uint8_t)((parity << 7U) | ((g_wire.ack & 3U) << 4U));
    return PROBER_STATUS_OK;
}

int main(void)
{
    /* 1. Dual-mode CPBR matching for CH32X315/V407, CH585M, and CH572D. */
    assert(wch_cpbr_matches_dual_mode(0x11538403U));
    assert(wch_cpbr_matches_dual_mode(0x11038403U));
    assert(wch_cpbr_matches_dual_mode(0x11838403U));
    assert(!wch_cpbr_matches_dual_mode(0x1103ffffU));
    assert(!wch_cpbr_matches_dual_mode(0x1183ffffU));
    assert(!wch_cpbr_matches_dual_mode(0x00000000U));
    for (uint32_t n = 0U; n < 16U; ++n) {
        const bool expected = (n == 0U || n == 5U || n == 8U);
        assert(wch_cpbr_matches_dual_mode(0x11038401U | (n << 20U)) == expected);
    }

    /* 2. CH585M and CH572D pullup-ACK (ack=3) qualify in exactly 4 frames. */
    const uint32_t dual_cpbrs[] = {0x11538403U, 0x11038403U, 0x11838403U};
    for (unsigned i = 0U; i < 3U; ++i) {
        memset(&g_wire, 0, sizeof(g_wire));
        g_wire.cpbr = dual_cpbrs[i];
        g_wire.dmstatus = 0x00430382U;
        g_wire.ack = 3U;
        assert(wch_rvswd_acquire(1000000U, false, false) == PROBER_STATUS_OK);
        assert(g_wire.frames == 4U);
        uint32_t val = 0U;
        assert(wch_rvswd_exchange(0x04U, 0U, &val) == PROBER_STATUS_OK);
        assert(val == 0xa5a50004U);
    }

    /* 3. CH32X035F8U6 zero-ACK (ack=0) qualifies only via parity-checked 0x7F. */
    memset(&g_wire, 0, sizeof(g_wire));
    g_wire.cpbr = 0x00000000U;
    g_wire.chip_id = 0x035e0631U;
    g_wire.dmstatus = 0x00030c82U;
    g_wire.ack = 0U;
    assert(wch_rvswd_acquire(15000000U, false, false) == PROBER_STATUS_OK);
    assert(g_wire.frames == 5U);
    uint32_t data[2] = {0U, 0U};
    uint32_t cs = 0U;
    assert(wch_rvswd_data1_triple(data, false, &cs) == PROBER_STATUS_OK);
    assert(data[0] == 0xa5a50004U && data[1] == 0xa5a50005U && cs == 0x08000002U);

    /* 4. Zero-ACK with corrupted parity on 0x7F must be rejected. */
    memset(&g_wire, 0, sizeof(g_wire));
    g_wire.chip_id = 0x035e0631U;
    g_wire.dmstatus = 0x00030c82U;
    g_wire.ack = 0U;
    g_wire.corrupt_parity = true;
    assert(wch_rvswd_acquire(1000000U, false, false) == PROBER_STATUS_IO_FAULT);
    assert(g_wire.stopped);

    /* 5. Shorted-low line (all zeros, valid even parity) must be rejected. */
    memset(&g_wire, 0, sizeof(g_wire));
    g_wire.cpbr = 0x00000000U;
    g_wire.chip_id = 0x00000000U;
    g_wire.dmstatus = 0x00000000U;
    g_wire.ack = 0U;
    assert(wch_rvswd_acquire(1000000U, false, false) == PROBER_STATUS_IO_FAULT);
    assert(g_wire.stopped);

    /* 6. Unrecognized chip ID with ack=0 must be rejected even if DMSTATUS looks valid. */
    memset(&g_wire, 0, sizeof(g_wire));
    g_wire.chip_id = 0x035e0632U;
    g_wire.dmstatus = 0x00030c82U;
    g_wire.ack = 0U;
    assert(wch_rvswd_acquire(1000000U, false, false) == PROBER_STATUS_IO_FAULT);
    assert(g_wire.stopped);

    /* 7. Disconnected pull-up line (all 1s, ack=3) must be rejected in 4+4 frames (no 0x7F probe). */
    memset(&g_wire, 0, sizeof(g_wire));
    g_wire.cpbr = 0xffffffffU;
    g_wire.dmstatus = 0xffffffffU;
    g_wire.ack = 3U;
    g_wire.corrupt_parity = true;
    assert(wch_rvswd_acquire(1000000U, false, false) == PROBER_STATUS_IO_FAULT);
    assert(g_wire.frames == 8U);
    assert(g_wire.stopped);

    /* 8. Standard ack=1 target keeps exact 4-frame attach. */
    memset(&g_wire, 0, sizeof(g_wire));
    g_wire.cpbr = 0x00000000U;
    g_wire.dmstatus = 0x00030c82U;
    g_wire.ack = 1U;
    assert(wch_rvswd_acquire(1000000U, false, false) == PROBER_STATUS_OK);
    assert(g_wire.frames == 4U);

    return 0;
}
