/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include <assert.h>

#include "probex_paced_engine.h"
#include "hpm_usb_completion.h"
#include "probex_stream.h"
#include "tunnel_dispatch.h"

typedef struct {
    bool ready;
    bool preempt;
    bool reset;
    unsigned frames;
} test_stream_t;

static bool active(void *ctx)
{
    return !((test_stream_t *)ctx)->reset;
}

static bool ready(void *ctx)
{
    return ((test_stream_t *)ctx)->ready;
}

static probex_status_t take(void *ctx, struct probex_vendor_tx_slot *slot, struct tunnel_reply *reply)
{
    (void)slot;
    test_stream_t *const stream = ctx;
    assert(stream->ready);
    stream->ready = false;
    reply->opcode = 42;
    ++stream->frames;
    return PROBER_STATUS_OK;
}

static void reset(void *ctx)
{
    ((test_stream_t *)ctx)->reset = true;
}

static probex_stream_profile_t profile(void *ctx)
{
    return ((test_stream_t *)ctx)->preempt ? PROBEX_STREAM_PROFILE_TIMER_PREEMPT : PROBEX_STREAM_PROFILE_COOPERATIVE;
}

static bool allows_request(const tunnel_frame_t *request)
{
    return request->opcode == 42U;
}

int main(void)
{
    /* Continuous IN must not hide an OUT cancellation or vice versa. */
    const uint32_t in_mask = 1U << 17, out_mask = 1U << 2, cdc = 1U << 3;
    bool last_out = false;
    for (unsigned i = 0; i < 100U; ++i) {
        const uint32_t done = in_mask | out_mask | cdc;
        const uint32_t chosen = hpm_paced_vendor_completion(done, in_mask, out_mask, last_out);
        assert(chosen == (i % 2U ? in_mask : out_mask));
        last_out = chosen == out_mask;
        assert(hpm_paced_vendor_completion(cdc, in_mask, out_mask, last_out) == 0U);
        assert(hpm_paced_vendor_completion(in_mask | cdc, in_mask, out_mask, last_out) == in_mask);
        assert(hpm_paced_vendor_completion(out_mask | cdc, in_mask, out_mask, last_out) == out_mask);
    }

    /* Derive the scan budget from the clock, including off-grid rates. */
    assert(probex_paced_word_plan(360000000, 10000000, 10, 10) == PROBEX_WORD_TIMER);
    assert(probex_paced_word_plan(360000000, 10000000, 11, 10) == PROBEX_WORD_FALLBACK);
    assert(probex_paced_word_plan(360000000, 10000000, 8, 19) == PROBEX_WORD_TIMER);
    assert(probex_paced_word_plan(360000000, 8000000, 8, 20) == PROBEX_WORD_TIMER);
    assert(probex_paced_word_plan(360000000, 12345678, 8, 13) == PROBEX_WORD_TIMER);
    assert(probex_paced_word_plan(360000000, 10000000, 8, 33) == PROBEX_WORD_GUARDED);
    assert(probex_paced_word_plan(360000000, 1000000, 8, 100) == PROBEX_WORD_FOREGROUND);
    assert(probex_paced_word_plan(360000000, 20000000, 19, 20) == PROBEX_WORD_FALLBACK);
    assert(probex_paced_word_plan(360000000, 0, 0, 10) == PROBEX_WORD_FALLBACK);
    assert(probex_paced_word_plan(360000000, 25000000, 11, 5) == PROBEX_WORD_TIMER);
    assert(probex_paced_word_plan(360000000, 30000000, 0, 5) == PROBEX_WORD_TIMER);
    assert(probex_paced_word_plan(360000000, 20000000, 0, 6) == PROBEX_WORD_TIMER);

    assert(probex_paced_timer_tick(20000000U, 5U, 1U, true, false, 360000000U, 1128U) == 0U);
    assert(probex_paced_timer_tick(20000000U, 6U, 1U, true, false, 360000000U, 1128U) == 6U);
    assert(probex_paced_timer_tick(30000000U, 5U, 1U, true, false, 360000000U, 852U) == 5U);
    assert(probex_paced_timer_tick(30000000U, 5U, 1U, true, false, 360000000U, 1171U) == 0U);
    assert(probex_paced_timer_tick(30000000U, 33U, 1U, true, true, 360000000U, 1348U) == 33U);
    assert(probex_paced_timer_tick(30000000U, 33U, 1U, true, false, 360000000U, 1348U) == 0U);
    assert(probex_paced_timer_tick(30000000U, 33U, 1U, true, true, 360000000U, 7723U) == 0U);
    assert(probex_paced_timer_tick(30000000U, 33U, 1U, false, true, 360000000U, 1348U) == 0U);
    assert(probex_paced_timer_tick(30000000U, 20U, 4U, true, true, 360000000U, 852U) == 5U);

    assert(probex_paced_swd_lead(5U * 360U, 612U) == 360U);
    assert(probex_paced_swd_lead(6U * 360U, 612U) == 432U);
    assert(probex_paced_swd_lead(10U * 360U, 612U) == 612U);

    /* Both boards use 18 and 12 CPU cycles per clock at their two
     * compact rates. One idle has already been sent by the reader. */
    for (unsigned apv2 = 0U; apv2 <= 1U; ++apv2) {
        assert(probex_paced_swd_tail(18U, 32U, 6U, 360000000U, apv2) == 11U);
        assert(probex_paced_swd_tail(12U, 32U, 5U, 360000000U, apv2) == 15U);
    }
    assert(probex_paced_swd_tail(18U, 32U, 7U, 360000000U, true) == 15U);
    assert(probex_paced_swd_tail(18U, 10U, 6U, 360000000U, false) == 0U);
    assert(probex_paced_swd_tail(18U, 11U, 6U, 360000000U, false) == 11U);
    assert(probex_paced_swd_tail(18U, 32U, 5U, 360000000U, false) == 0U);
    assert(probex_paced_swd_tail(12U, 32U, 0U, 360000000U, false) == 0U);
    assert(probex_paced_swd_tail(0U, 32U, 6U, 360000000U, false) == 0U);
    assert(probex_paced_swd_tail(12U, 32U, 5U, 0U, false) == 0U);
    /* One cycle beyond an exact interval requires one more clock. */
    assert(probex_paced_swd_tail(18U, 32U, 8U, 360000001U, false) == 12U);
    for (unsigned cycles = 4U; cycles <= 72U; ++cycles) {
        for (unsigned tick = 1U; tick <= 32U; ++tick) {
            const unsigned tail = probex_paced_swd_tail(cycles, 32U, tick, 360000000U, false);
            const unsigned budget = tick * 360U * 65U / 100U;
            /* Independently search for the shortest legal tail. The
             * 400 ns margin spans 144 cycles at this CPU frequency. */
            unsigned expected = 0U;
            for (unsigned n = 7U; n <= 32U; ++n) {
                if ((n - 3U) * cycles >= 144U && (47U + n) * cycles + 304U <= budget) {
                    expected = n;
                    break;
                }
            }
            assert(tail == expected);
        }
    }

    /* Single-word APv1 uses a complete packet only when both the slot
     * and the negotiated frame fit. Test the 65% boundary independently
     * of any board clock table, including the last short-period tick. */
    for (unsigned period = 5U; period <= 32U; ++period) {
        const unsigned budget = 360U * period * 65U / 100U;
        assert(probex_paced_swd_packet_fits(period, 10000U, 341U, 340U, 360000000U, budget));
        assert(!probex_paced_swd_packet_fits(period, 10000U, 341U, 340U, 360000000U, budget + 1U));
    }
    assert(probex_paced_swd_packet_fits(10U, 10000U, 340U, 340U, 360000000U, 1672U));
    assert(probex_paced_swd_packet_fits(8U, 12500U, 341U, 340U, 360000000U, 1348U));
    assert(!probex_paced_swd_packet_fits(10U, 10000U, 341U, 340U, 360000000U, 0U));
    assert(!probex_paced_swd_packet_fits(10U, 0U, 341U, 340U, 360000000U, 1672U));
    assert(!probex_paced_swd_packet_fits(33U, 10000U, 341U, 340U, 360000000U, 1672U));
    assert(!probex_paced_swd_packet_fits(10U, 10000U, 339U, 340U, 360000000U, 1672U));
    assert(probex_paced_swd_packet_fits(10U, 224U, 16U, 340U, 360000000U, 1672U));
    assert(!probex_paced_swd_packet_fits(10U, 225U, 16U, 340U, 360000000U, 1672U));

    /* 25 k groups/s for four words. The maximum is still wire-clock dependent. */
    for (unsigned words = 1U; words <= 4U; ++words) {
        assert(probex_paced_window_tick(20000000U, 10U * words, words) == 10U);
        assert(probex_paced_window_tick(30000000U, 10U * words, words) == 10U);
        assert(probex_paced_window_tick(20000000U, 6U * words, words) == 6U);
        assert(probex_paced_window_tick(20000000U, 5U * words, words) == 0U);
        assert(probex_paced_window_tick(30000000U, 5U * words, words) == 5U);
        assert(probex_paced_window_tick(30000000U, 4U * words, words) == 0U);
    }
    assert(!probex_paced_window_tick(30000000U, 41U, 4U));
    assert(!probex_paced_window_tick(30000000U, 40U, 0U));
    assert(!probex_paced_window_tick(30000000U, 40U, 5U));
    assert(!probex_paced_window_tick(15000000U, 40U, 4U));
    /* The standard APv2 packet depends on the wire budget, not a rate table. */
    for (unsigned words = 1; words <= 4; ++words) {
        assert(probex_paced_apv2_tick(100000U, 988U * words, words) == 988U);
        assert(!probex_paced_apv2_tick(100000U, 987U * words, words));
        assert(probex_paced_apv2_tick(7500000U, 20U * words, words) == 20U);
        assert(!probex_paced_apv2_tick(7500000U, 19U * words, words));
    }
    assert(!probex_paced_apv2_tick(1000000U, 1000U, 3U));
    assert(!probex_paced_apv2_tick(0U, 1000U, 1U));
    assert(!probex_paced_apv2_tick(1000000U, 1000U, 0U));
    assert(!probex_paced_apv2_tick(1000000U, 1000U, 5U));

    assert(probex_paced_timer_tick(25000000U, 5U, 1U, true, false, 360000000U, 1121U) == 0U);

    static const probex_stream_ops_t ops = {
        .name = "test",
        .tunnel = 3,
        .owns_debug_batch = true,
        .allows_request = allows_request,
        .is_active = active,
        .has_ready_frame = ready,
        .take_ready_frame = take,
        .reset = reset,
        .profile = profile,
        .cdc_out_hold = ready,
    };
    test_stream_t first = {.ready = true}, second = {0};
    tunnel_reply_t reply = {0};
    tunnel_frame_t request = {0};

    assert(!probex_stream_is_active());
    assert(!probex_stream_owns_debug_batch() && probex_stream_allows_request(&request));
    assert(probex_stream_rt_source() == NULL);
    assert(probex_stream_profile() == PROBEX_STREAM_PROFILE_NONE);
    assert(!probex_stream_has_ready_frame() && !probex_stream_cdc_out_hold());
    assert(probex_stream_take_ready_frame(NULL, &reply) == PROBER_STATUS_UNAVAILABLE);

    assert(probex_stream_register(&ops, &first));
    assert(!probex_stream_register(&ops, &second));
    probex_stream_unregister(&ops, &second);
    assert(probex_stream_is_active());
    assert(probex_stream_owns_debug_batch() && !probex_stream_allows_request(&request));
    request.opcode = 42U;
    assert(probex_stream_allows_request(&request));
    assert(probex_stream_tunnel() == 3 && probex_stream_rt_source() == &ops.rt_source);
    assert(probex_stream_profile() == PROBEX_STREAM_PROFILE_COOPERATIVE);
    first.preempt = true;
    assert(probex_stream_profile() == PROBEX_STREAM_PROFILE_TIMER_PREEMPT);
    assert(probex_stream_has_ready_frame() && probex_stream_cdc_out_hold());
    assert(probex_stream_take_ready_frame(NULL, &reply) == PROBER_STATUS_OK);
    assert(reply.opcode == 42 && first.frames == 1 && !probex_stream_has_ready_frame());
    assert(!probex_stream_take_pending_reply(&reply));

    probex_stream_reset();
    assert(first.reset && !second.reset && !probex_stream_is_active());
    request.opcode = 0U;
    assert(!probex_stream_owns_debug_batch() && probex_stream_allows_request(&request));
    assert(probex_stream_register(&ops, &second));
    probex_stream_unregister(&ops, &second);
    assert(probex_stream_profile() == PROBEX_STREAM_PROFILE_NONE);
}
