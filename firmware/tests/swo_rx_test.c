/* SPDX-License-Identifier: BSD-3-Clause */
#include "swo_rx_model.h"
#include "../ports/hpm/uart_rx_span.h"

void cdc_uart_bridge_reset(void)
{
    s_session_reset_requested = true;
}

static probex_session_t session = {.hello_complete = true, .host_max_rx_body = PROBER_MAX_WIRE_PAYLOAD};
static tunnel_reply_t reply;
static uint8_t *const out = reply.body;

enum { RATE_COUNT = SWO_MAX_BAUD == 10000000,
       RATE_SIZE = 16 + 4 * RATE_COUNT };

static unsigned command(unsigned op, unsigned arg)
{
    uint8_t body[5] = {op};
    probex_store_le32(body + 1, arg);
    tunnel_frame_t request = {.tunnel_id = 0x03, .opcode = 0x11, .body = body, .body_length = sizeof(body)};
    unsigned rc = handle_swo(&session, &request, &reply);
    assert(!locked && reply.opcode == 0x11 && reply.status == rc);
    if (rc)
        assert(!reply.body_length);
    else if (op == SWO_RATES) {
        const uint8_t prefix[] = {1, 6, 1, RATE_COUNT, 0x10, 0x27, 0, 0};
        assert(reply.body_length == RATE_SIZE && !memcmp(out, prefix, sizeof(prefix)));
        assert(probex_load_le32(out + 8) == SWO_MAX_BAUD);
        assert(probex_load_le32(out + 12) == 8000000);
        if (RATE_COUNT >= 1)
            assert(probex_load_le32(out + 16) == 10000000);
    } else {
        assert((out[2] & 0x80U) == (op == SWO_CAPS ? 0x80U : 0U));
        assert(out[0] == 1 && out[1] == op && probex_load_le32(out + 20) == 8192);
    }
    return rc;
}

/* A pending DMA completion would be retired by the normal command path. */
static void check_rates(void)
{
    swo_capture_t capture;
    memcpy(&capture, &swo, sizeof(capture));
    const unsigned polls = polled, rx = produced, consumed = s_uart_rx_consumed_bytes, rate = baud;
    const bool owned = pin, stopped = halted, reset = s_session_reset_requested, dtr = s_dtr;
    const bool polling = s_uart_dma_polled;
    s_uart_dma_polled = tc_pending = true;
    session.host_max_rx_body = RATE_SIZE;
    probex_session_t saved;
    memcpy(&saved, &session, sizeof(saved));
    assert(!command(SWO_RATES, 0));
    assert(command(SWO_RATES, 1) == PROBER_STATUS_INVALID_ARGUMENT);
    assert(command(SWO_RATES, 0x80000000U) == PROBER_STATUS_INVALID_ARGUMENT);
    assert(!memcmp(&session, &saved, sizeof(session)));
    memset(out, 0xa5, RATE_SIZE);
    for (unsigned cap = 0; cap < RATE_SIZE; ++cap) {
        session.host_max_rx_body = cap;
        assert(command(SWO_RATES, 0) == PROBER_STATUS_OVERFLOW);
        for (unsigned i = 0; i < RATE_SIZE; ++i)
            assert(out[i] == 0xa5);
    }
    session.host_max_rx_body = PROBER_MAX_WIRE_PAYLOAD;
    assert(tc_pending && polled == polls && produced == rx && s_uart_rx_consumed_bytes == consumed);
    assert(baud == rate && pin == owned && halted == stopped && reset == s_session_reset_requested && dtr == s_dtr);
    assert(!memcmp(&capture, &swo, sizeof(swo)));
    tc_pending = false;
    s_uart_dma_polled = polling;
}

/* Model 8N1 bursts between host reads, using the real DMA span limits.
 * This checks accounting and data integrity, not wall-clock throughput. */
static void check_dma_boundaries(void)
{
    const unsigned size = sizeof(s_uart_rx_dma_buffer);
    unsigned offset = 0;
    s_uart_dma_polled = false;
    assert(!command(SWO_START, SWO_MAX_BAUD));
    for (unsigned step = 0; step < 1024; ++step) {
        unsigned pending = (1 + step % 8) * (SWO_MAX_BAUD / 10000);
        while (pending) {
            const unsigned span = uart_rx_span(size, produced, s_uart_rx_consumed_bytes);
            assert(span);
            const unsigned n = pending < span ? pending : span;
            for (unsigned i = 0; i < n; ++i)
                s_uart_rx_dma_buffer[(produced + i) % size] = (uint8_t)(produced + i);
            produced += n;
            pending -= n;
            if (n == span)
                tc_pending = true;
        }
        while (offset != produced) {
            assert(!command(SWO_READ, swo.id) && !out[2] && !tc_pending);
            assert(probex_load_le32(out + 12) == offset && reply.body_length > SWO_HEADER);
            for (unsigned i = SWO_HEADER; i < reply.body_length; ++i, ++offset)
                assert(out[i] == (uint8_t)offset);
        }
    }
    produced += size;
    assert(!uart_rx_span(size, produced, s_uart_rx_consumed_bytes));
    assert(!command(SWO_STATUS, swo.id) && !out[2]);
    ++s_stats.uart_rx_overrun_errors;
    assert(!command(SWO_STATUS, swo.id) && out[2] == SWO_GAP);
    assert(!command(SWO_STOP, swo.id) && out[2] == SWO_GAP);
    assert(!command(SWO_RELEASE, swo.id) && !pin && baud == 115200);
    s_session_reset_requested = false;
}

static void check_cdc_restore(void)
{
    const struct cdc_line_coding saved = s_active_line_coding;
    s_active_line_coding.dwDTERate = 1000000;
    assert(uart_configure(&s_active_line_coding) == status_success);
    const unsigned root = uart_root, osc = uart.OSCR, div = uart.DLL;
    assert(swo_baud() == 1000000);

    /* The DMA position check fails after the UART has been reconfigured. */
    unstable = true;
    assert(command(SWO_START, SWO_MAX_BAUD) == PROBER_STATUS_BUSY);
    unstable = false;
    assert(!pin && !swo.state && baud == 1000000);
    assert(uart_root == root && uart.OSCR == osc && uart.DLL == div);

    for (unsigned reset = 0; reset < 2; ++reset) {
        assert(!command(SWO_START, SWO_MAX_BAUD));
        assert(pin && uart_root != root && swo_baud() == SWO_MAX_BAUD);
        if (reset) {
            probex_swo_reset();
            assert(s_session_reset_requested);
            uart_lock();
            swo_release();
            uart_unlock(1);
        } else {
            assert(!command(SWO_STOP, swo.id));
            assert(!command(SWO_RELEASE, swo.id));
        }
        assert(!pin && !swo.state && !halted && !s_uart_rx_dma_fault);
        assert(baud == 1000000 && swo_baud() == baud);
        assert(uart_root == root && uart.OSCR == osc && uart.DLL == div);
        s_session_reset_requested = false;
    }
    s_active_line_coding = saved;
    assert(uart_configure(&s_active_line_coding) == status_success);
}

int main(void)
{
    assert(PROBER_TUNNEL_ARM == 0x03 && ARM_OP_SWO == 0x11);
    assert(handle_swo(&session, &(tunnel_frame_t){.body_length = 4}, &reply) == PROBER_STATUS_LENGTH_MISMATCH);
    s_uart_dma_polled = true;
    for (unsigned profile = 0; profile <= 7; profile++) {
        if (profile == AKALINK_LITE)
            continue;
        board.profile_id = profile;
        for (unsigned op = 0; op <= SWO_RATES; op++)
            assert(command(op, 2000000) == PROBER_STATUS_UNAVAILABLE);
    }
    assert(!polled && !pin && !baud);
    board.profile_id = AKALINK_LITE;
    s_uart_dma_polled = false;
    jtag = true;
    check_rates();
    assert(!command(SWO_CAPS, 0));
    assert(command(SWO_START, 2000000) == PROBER_STATUS_RESOURCE_CONFLICT);
    jtag = false;
    conflict = true;
    assert(command(SWO_START, 2000000) == PROBER_STATUS_RESOURCE_CONFLICT);
    conflict = false;
    s_uart_rx_loan_length = true;
    assert(command(SWO_START, 2000000) == PROBER_STATUS_BUSY);
    s_uart_rx_loan_length = false;
    s_uart_tx_dma_active = true;
    assert(command(SWO_START, 2000000) == PROBER_STATUS_BUSY);
    s_uart_tx_dma_active = false;
    assert(!command(SWO_CAPS, 0) && !pin && probex_load_le32(out + 8) == SWO_MAX_BAUD);
    assert(command(SWO_START, 0) == PROBER_STATUS_INVALID_ARGUMENT);
    assert(command(SWO_START, 8000001) == PROBER_STATUS_INVALID_ARGUMENT);
    assert(command(SWO_START, 16000000) == PROBER_STATUS_INVALID_ARGUMENT);
    assert(command(SWO_START, SWO_MAX_BAUD + 1) == PROBER_STATUS_INVALID_ARGUMENT);
    assert(!baud && !pin);
    if (SWO_MAX_BAUD == 8000000)
        assert(command(SWO_START, 10000000) == PROBER_STATUS_INVALID_ARGUMENT);
    assert(command(SWO_START, 9999999) == PROBER_STATUS_INVALID_ARGUMENT);
    /* Reject a receiver just outside the 2% window before taking the pin. */
    clock_offset = 1600010;
    assert(command(SWO_START, SWO_MAX_BAUD) == PROBER_STATUS_INVALID_ARGUMENT);
    assert(!pin && !swo.state && baud == 115200);
    clock_offset -= 10;
    assert(!command(SWO_START, SWO_MAX_BAUD));
    clock_offset = 0;
    assert(!command(SWO_RELEASE, swo.id));
    s_session_reset_requested = false;
    assert(command(SWO_RATES + 1, 0) == PROBER_STATUS_INVALID_ARGUMENT);
    session.host_max_rx_body = SWO_HEADER;
    assert(command(SWO_START, 2000000) == PROBER_STATUS_OVERFLOW);
    session.host_max_rx_body = PROBER_MAX_WIRE_PAYLOAD;
    s_dtr = true;
    assert(command(SWO_START, 2000000) == PROBER_STATUS_BUSY && !pin);
    s_dtr = false;
    produced = UINT32_MAX - 512;
    assert(!command(SWO_START, SWO_MAX_BAUD) && pin && probex_load_le32(out + 8) == SWO_MAX_BAUD);
    unsigned id = probex_load_le32(out + 4);
    assert(id && command(SWO_READ, id + 1) == PROBER_STATUS_INVALID_STATE);
    assert(!command(SWO_READ, id) && reply.body_length == 24);
    tc_pending = true;
    assert(!command(SWO_READ, id) && polled == 1 && !tc_pending);
    assert(probex_swo_owned() && command(SWO_START, 2000000) == PROBER_STATUS_BUSY);
    s_dtr = true; /* DTR asserted during capture is replayed on release. */
    check_rates();
    unsigned consumed = 0;
    s_uart_dma_polled = true;
    for (unsigned block = 0; block < 2048; block++) {
        for (unsigned i = 0; i < 8192; i++) {
            s_uart_rx_dma_buffer[produced++ & 8191] = (uint8_t)(i + block);
        }
        unstable = true;
        assert(command(SWO_READ, id) == PROBER_STATUS_BUSY);
        unstable = false;
        assert(!command(SWO_STATUS, id) && probex_load_le32(out + 16) == 8192);
        if (block == 2047) {
            assert(!command(SWO_STOP, id) && out[3] == 2);
            produced += 5;
            check_rates();
        }
        for (unsigned part = 0; part < 2; part++) {
            assert(!command(SWO_READ, id) && reply.body_length == SWO_HEADER + SWO_MAX_CHUNK && !out[2]);
            assert(probex_load_le32(out + 12) == consumed && probex_load_le32(out + 16) == 4096 * (1 - part));
            for (unsigned i = 0; i < 4096; i++)
                assert(out[SWO_HEADER + i] == (uint8_t)(i + block));
            consumed += 4096;
        }
    }
    assert(polled && !command(SWO_READ, id) && reply.body_length == 24);
    assert(!command(SWO_STOP, id) && out[3] == 2 && !probex_load_le32(out + 16));
    assert(halted && probex_swo_owned() && pin && !cdc_dtr);
    conflict = true;
    assert(!command(SWO_RELEASE, id) && !pin && baud == 115200);
    assert(!halted && !probex_swo_owned() && cdc_dtr && out[3] == 0);
    conflict = s_dtr = false;
    assert(command(SWO_START, 2000000) == PROBER_STATUS_BUSY);
    s_session_reset_requested = false; /* foreground CDC reset completed */
    assert(!command(SWO_START, SWO_MAX_BAUD) && swo.id != id);
    id = swo.id;
    /* Repeat the same DMA pattern for a full 32-bit capture offset.
     * Shorten the last transfer to exercise a split read across zero. */
    for (uint64_t offset = 0; offset < (UINT64_C(1) << 32); offset += SWO_MAX_CHUNK) {
        const unsigned n = offset + SWO_MAX_CHUNK > UINT32_MAX ? SWO_MAX_CHUNK - 2 : SWO_MAX_CHUNK;
        produced += n;
        assert(!command(SWO_READ, id) && reply.body_length == SWO_HEADER + n && !out[2]);
        assert(probex_load_le32(out + 12) == offset && !probex_load_le32(out + 16));
    }
    produced += 5;
    session.host_max_rx_body = SWO_HEADER + 3;
    assert(!command(SWO_READ, id) && probex_load_le32(out + 12) == UINT32_MAX - 1);
    assert(reply.body_length == SWO_HEADER + 3 && probex_load_le32(out + 16) == 2);
    assert(!command(SWO_READ, id) && probex_load_le32(out + 12) == 1);
    ++s_stats.uart_rx_overrun_errors;
    ++s_stats.uart_rx_framing_errors;
    s_uart_rx_dma_fault = true;
    assert(!command(SWO_STATUS, swo.id) && out[2] == 7);
    assert(!command(SWO_CAPS, 0) && out[2] == 0x87 && swo.flags == 7);
    probex_swo_reset();
    check_rates();
    assert(s_session_reset_requested);
    assert(command(SWO_READ, id) == PROBER_STATUS_INVALID_STATE);
    uart_lock();
    swo_release();
    uart_unlock(1);
    assert(!pin && baud == 115200 && !swo.state && !s_uart_rx_dma_fault);
    s_session_reset_requested = false;
    check_dma_boundaries();
    check_cdc_restore();
    puts("PASS SWO DMA model: 16 MiB pattern + 4 GiB stream, ring and uint32 wrap, BUSY, frozen tail, errors, reset and CDC restore");
}
