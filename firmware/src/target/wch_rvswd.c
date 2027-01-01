/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "wch_rvswd.h"

#if PROBEX_ENABLE_WCH
#include "scan_overlay.h"

#include "probex_layout.h"
#include "wch_sdi.h"

#include <string.h>

#define RVSWD_DMSTATUS 0x11U
#define RVSWD_CPBR 0x7cU
#define RVSWD_CONFIG 0x7dU
#define RVSWD_SHADOW 0x7eU
#define RVSWD_OUTPUT_ENABLE 0x5aa50400U


static bool s_long_frame;
static bool s_allow_pullup_ack;
static bool s_allow_zero_ack;
static bool s_saw_zero_ack;
static bool s_release_read_early;
#ifdef PROBEX_WCH_PACKED_RVSWD
static bool s_x315;
#endif

static inline bool wch_chip_id_matches_zero_ack(uint32_t chip_id)
{
    return chip_id == 0x035e0631U; /* CH32X035F8U6 */
}

#if defined(PROBEX_WCH_PIO) || defined(PROBEX_WCH_DIRECT_SHORT)
static probex_status_t rvswd_phased_exchange(uint8_t address, uint16_t header, uint32_t write_data,
                                            bool write, wch_rvswd_capture_t *capture)
{
    (void)address;
#ifdef PROBEX_WCH_DIRECT_SHORT
    return probex_wch_rvswd_short((uint8_t)header, write_data, s_release_read_early, capture);
#else
    return probex_wch_rvswd_pio_short((uint8_t)header, write_data, s_release_read_early, capture);
#endif
}
#elif !defined(PROBEX_WCH_PACKED_RVSWD)
static PROBEX_SCAN_SHARED_RAMFUNC void put_wire_value(uint8_t *symbols, unsigned bits, uint32_t value)
{
    while (bits != 0U)
        *symbols++ = (uint8_t)((value >> --bits) & 1U);
}

static PROBEX_SCAN_SHARED_RAMFUNC probex_status_t rvswd_phased_exchange(uint8_t address, uint16_t header, uint32_t write_data,
                                           bool write, wch_rvswd_capture_t *capture)
{
    uint8_t symbols[WCH_RVSWD_FRAME_SLOTS];
    const unsigned slots = s_long_frame ? WCH_RVSWD_FRAME_SLOTS : WCH_RVSWD_SHORT_FRAME_SLOTS;
    memset(symbols, WCH_RVSWD_RELEASE, slots);
    if (s_long_frame) {
        put_wire_value(symbols, 7U, address);
        memset(symbols + WCH_RVSWD_LONG_TX_DATA_START, write ? WCH_RVSWD_PAYLOAD_BIT : 0U, 32U);
        put_wire_value(symbols + 39U, 2U, write ? 2U : 1U);
        symbols[41] = 0U;
    } else {
        put_wire_value(symbols, 8U, header);
        symbols[8] = (uint8_t)__builtin_parity(header);
        symbols[12] = 0U;
        symbols[13] = WCH_RVSWD_HOST_HIGH;
        if (!write && s_release_read_early)
            symbols[13] = WCH_RVSWD_RELEASE;
        if (write) {
            memset(symbols + WCH_RVSWD_SHORT_TX_DATA_START, WCH_RVSWD_PAYLOAD_BIT, 32U);
            symbols[46] = (uint8_t)__builtin_parity(write_data);
        }
        symbols[50] = WCH_RVSWD_HOST_HIGH;
        symbols[51] = WCH_RVSWD_HOST_HIGH;
    }

    return probex_wch_rvswd_run(symbols, slots, true, write ? &write_data : NULL, capture);
}

#else
static probex_status_t rvswd_phased_exchange(uint8_t address, uint16_t header, uint32_t write_data,
                                            bool write, wch_rvswd_capture_t *capture)
{
    const bool pullup = s_allow_pullup_ack || (!write && address == RVSWD_CPBR);
    return probex_wch_rvswd_fast_short((uint8_t)header, write ? &write_data : NULL,
                                       s_release_read_early, pullup, capture);
}
#endif

static inline __attribute__((always_inline))
probex_status_t rvswd_check_reply(uint8_t address, bool write, const wch_rvswd_capture_t *capture,
                                 uint32_t *read_data)
{
    /* X315, V407, CH585M and CH572D can leave the status slots high with a
     * complete reply; CH32X035F8U6 can drive 00 in the status slots while
     * preserving even parity. Qualify each exception from a parity-checked
     * CPBR or chip ID response before allowing it on other transactions. */
    const bool short_reply_probe = !s_long_frame && address == RVSWD_CPBR && !write &&
        wch_cpbr_matches_dual_mode(capture->payload);
    const bool zero_ack_probe = !s_long_frame && address == 0x7fU && !write &&
        wch_chip_id_matches_zero_ack(capture->payload);
    const bool short_ack_zero = ((capture->tail >> 4U) & 3U) == 0U;
    if (!s_long_frame) {
#ifdef PROBEX_WCH_PACKED_RVSWD
        /* Hardware checked the parity and ACK before allowing another
         * frame. The CPBR exception still requires the actual signature. */
        if (!s_allow_pullup_ack && !short_reply_probe && ((capture->tail >> 4U) & 3U) == 3U)
            return PROBER_STATUS_BUSY;
        (void)zero_ack_probe;
#else
        const probex_status_t status = wch_rvswd_short_status_ex(
            capture, write, s_allow_pullup_ack || short_reply_probe,
            s_allow_zero_ack || zero_ack_probe);
        if (status != PROBER_STATUS_OK) {
            if (short_ack_zero)
                s_saw_zero_ack = true;
            return status;
        }
#endif
    } else {
        const unsigned ack = (capture->tail >> 6U) & 3U;
        if (ack != 0U)
            return ack == 3U ? PROBER_STATUS_BUSY : PROBER_STATUS_IO_FAULT;
    }
    if (read_data != NULL) {
        if (short_reply_probe)
            s_allow_pullup_ack = true;
        if (zero_ack_probe && short_ack_zero)
            s_allow_zero_ack = true;
        *read_data = capture->payload;
    }
    return PROBER_STATUS_OK;
}

PROBEX_SCAN_SHARED_RAMFUNC
probex_status_t wch_rvswd_exchange(uint8_t address, uint32_t write_data, uint32_t *read_data)
{
    if (address >= 1U << WCH_RVSWD_ADDRESS_BITS)
        return PROBER_STATUS_INVALID_ARGUMENT;

    wch_rvswd_capture_t capture;
    const bool write = read_data == NULL;
#ifdef PROBEX_WCH_PACKED_RVSWD
    if (address == 0x7fU)
        s_x315 = false;
#endif
    const uint16_t header = ((uint16_t)address << 1U) | write;
    const probex_status_t status =
        rvswd_phased_exchange(address, header, write_data, write, &capture);
    if (status != PROBER_STATUS_OK)
        return status;

    probex_status_t reply = rvswd_check_reply(address, write, &capture, read_data);
#ifdef PROBEX_WCH_RETRY_STATUS_READS
    /* Only these two registers are side-effect free. DATA and PROGBUF
     * reads can trigger autoexec. Never replay them or any write. */
    if (!write && (address == RVSWD_DMSTATUS || address == 0x7fU)) {
        for (unsigned i = 0; i < 2U &&
             (reply == PROBER_STATUS_BUSY || reply == PROBER_STATUS_IO_FAULT); ++i) {
            const probex_status_t retry = rvswd_phased_exchange(address, header, 0, false, &capture);
            if (retry != PROBER_STATUS_OK)
                return retry;
            reply = rvswd_check_reply(address, false, &capture, read_data);
        }
    }
#endif
#ifdef PROBEX_WCH_PACKED_RVSWD
    if (address == 0x7fU && !write && reply == PROBER_STATUS_OK)
        s_x315 = *read_data == 0x31500010U;
#endif
    return reply;
}


#ifdef PROBEX_WCH_PACKED_RVSWD
bool wch_rvswd_pullup_ack(void)
{
    return s_allow_pullup_ack;
}

bool wch_rvswd_x315(void)
{
    return s_x315;
}

PROBEX_SCAN_SHARED_RAMFUNC
probex_status_t wch_rvswd_data0_pair(uint32_t *data, bool write, uint32_t *abstractcs)
{
    return probex_wch_rvswd_data0_pair(data, write, s_allow_pullup_ack, abstractcs);
}
#endif

#ifdef PROBEX_WCH_PIO
probex_status_t wch_rvswd_batch(uint8_t address, wch_rvswd_batch_t *batch)
{
    if (!batch || address >= (1U << WCH_RVSWD_ADDRESS_BITS) || ((batch->write == NULL) == (batch->read == NULL)) ||
        (batch->abstractcs && (address != 4U || !batch->poll_limit)) || batch->words > SIZE_MAX / 4U)
        return PROBER_STATUS_INVALID_ARGUMENT;
    batch->completed = batch->frames = 0;
    /* CPBR can change the negotiated ACK policy. Keep its signature check.
     * Zero-ACK targets also run through the common checked exchange loop. */
    if ((address == RVSWD_CPBR && batch->read) || s_allow_zero_ack) {
        for (; batch->completed < batch->words; ++batch->completed) {
            uint32_t value = batch->write ? probex_load_le32(batch->write + 4U * batch->completed) : 0U;
            ++batch->frames;
            probex_status_t status = wch_rvswd_exchange(address, value, batch->write ? NULL : &value);
            if (status != PROBER_STATUS_OK) return status;
            if (batch->abstractcs) {
                unsigned polls = batch->poll_limit;
                do {
                    if (!polls--) return PROBER_STATUS_TIMEOUT;
                    ++batch->frames;
                    status = wch_rvswd_exchange(WCH_RVSWD_DMI_ABSTRACTCS, 0U, batch->abstractcs);
                    if (status != PROBER_STATUS_OK) return status;
                } while (*batch->abstractcs & batch->busy_mask);
                if (*batch->abstractcs & batch->error_mask) return PROBER_STATUS_OK;
            }
            if (batch->read)
                probex_store_le32(batch->read + 4U * batch->completed, value);
        }
        return PROBER_STATUS_OK;
    }
    const uint8_t header = (address << 1) | (batch->write != NULL);
    return probex_wch_rvswd_pio_batch(header, s_release_read_early, s_allow_pullup_ack, batch);
}
#endif

bool wch_rvswd_data1_available(void)
{
    return !s_long_frame;
}

PROBEX_SCAN_SHARED_RAMFUNC
probex_status_t wch_rvswd_data1_triple(uint32_t data[2], bool write, uint32_t *abstractcs)
{
    const probex_status_t fast = s_allow_zero_ack
        ? PROBER_STATUS_UNAVAILABLE
        : probex_wch_rvswd_data1_triple(data, write, s_allow_pullup_ack, abstractcs);
    if (fast != PROBER_STATUS_UNAVAILABLE || !abstractcs)
        return fast;
    for (unsigned i = 0U; i < 2U; ++i) {
        probex_status_t status = wch_rvswd_exchange((uint8_t)(4U + i), write ? data[i] : 0U,
                                                   write ? NULL : &data[i]);
        if (status != PROBER_STATUS_OK)
            return status;
    }
    return wch_rvswd_exchange(WCH_RVSWD_DMI_ABSTRACTCS, 0U, abstractcs);
}

static probex_status_t rvswd_attach(uint32_t clock_hz, bool long_frame, bool narrow_reply)
{
    s_allow_pullup_ack = false;
    s_allow_zero_ack = false;
    s_saw_zero_ack = false;
#ifdef PROBEX_WCH_PACKED_RVSWD
    s_x315 = false;
#endif
    probex_status_t status = probex_wch_rvswd_start(clock_hz, narrow_reply);
    if (status != PROBER_STATUS_OK)
        return status;
    s_long_frame = long_frame;
#if !defined(PROBEX_WCH_PACKED_RVSWD) && !defined(PROBEX_WCH_PIO) && !defined(PROBEX_WCH_DIRECT_SHORT)
    if (long_frame) {
        status = probex_wch_rvswd_run(NULL, 100U, true, NULL, NULL);
        if (status == PROBER_STATUS_OK)
            status = probex_wch_rvswd_run(NULL, 99U, false, NULL, NULL);
    }
#endif
    /* The unlock sequence advances even when the first response is BUSY,
     * or when a zero-ACK short-frame target (CH32X035F8U6) drives 00.
     * Parity-checked CPBR / 0x7F and DMSTATUS then distinguish a responding
     * target from an unattached or shorted line. */
    if (status == PROBER_STATUS_OK)
        status = wch_rvswd_exchange(RVSWD_SHADOW, RVSWD_OUTPUT_ENABLE, NULL);
    if (status == PROBER_STATUS_OK || status == PROBER_STATUS_BUSY ||
        (!long_frame && status == PROBER_STATUS_IO_FAULT && s_saw_zero_ack))
        status = wch_rvswd_exchange(RVSWD_CONFIG, RVSWD_OUTPUT_ENABLE, NULL);
    if (status == PROBER_STATUS_OK || status == PROBER_STATUS_BUSY ||
        (!long_frame && status == PROBER_STATUS_IO_FAULT && s_saw_zero_ack)) {
        uint32_t dmstatus;
        if (!long_frame) {
            (void)wch_rvswd_exchange(RVSWD_CPBR, 0U, &dmstatus);
            if (!s_allow_pullup_ack && s_saw_zero_ack)
                (void)wch_rvswd_exchange(0x7fU, 0U, &dmstatus);
        }
        status = wch_rvswd_exchange(RVSWD_DMSTATUS, 0U, &dmstatus);
        if (status == PROBER_STATUS_BUSY || (status == PROBER_STATUS_OK &&
            ((dmstatus & 15U) != 2U || (narrow_reply && !s_allow_pullup_ack))))
            status = PROBER_STATUS_IO_FAULT;
    }
    if (status != PROBER_STATUS_OK)
        probex_wch_rvswd_stop();
    return status;
}

probex_status_t wch_rvswd_acquire(uint32_t clock_hz, bool long_frame, bool narrow_reply)
{
    if (!wch_rvswd_clock_supported(clock_hz) || long_frame)
        return PROBER_STATUS_INVALID_ARGUMENT;
#ifdef PROBEX_WCH_PACKED_RVSWD
    
    s_release_read_early = !narrow_reply;
#else
    /* At 600 and 700 kHz the balanced reply needs the early handoff on the
     * first CPBR read, before a late release can shift the reply. */
    s_release_read_early = (clock_hz == 600000U || clock_hz == 700000U) && !narrow_reply;
#endif
    const probex_status_t status = rvswd_attach(clock_hz, false, narrow_reply);
    if (status == PROBER_STATUS_IO_FAULT || status == PROBER_STATUS_TIMEOUT) {
        s_release_read_early = !s_release_read_early;
        return rvswd_attach(clock_hz, false, narrow_reply);
    }
    return status;
}
#endif /* PROBEX_ENABLE_WCH */
