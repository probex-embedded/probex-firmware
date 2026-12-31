/* SPDX-License-Identifier: BSD-3-Clause */
/* HPM5100EVK RevB. Drive the actual discovery handlers, TAP and GPIO packing
 * against a one-bit-at-a-time model at the ProbeX OB board interface. */
#include <assert.h>
#include <stdio.h>
#include "probex_ob/jtag_clocks.h"
#include "riscv_dtm_internal.h"
#include "jtag_tap.h"
#include "tunnel_riscv.c"

enum { IDCODE = 0x1000563dU, DTMCS = 0x7071U };
static const probex_board_info_t ob = {
    .cpu_clock_hz = 360000000U, .dmi_41_variable_idle = true,
    .jtag_max_clock_hz = PROBEX_OB_FGPIO_JTAG_MAX_HZ,
};
static jtag_tap_state_t state;
static unsigned ir, width, shifted, fast_frames, ir_probes, dmi_probes;
static uint64_t shift;
static uint32_t active_hz;

const probex_board_info_t *probex_board_info(void) { return &ob; }
bool probex_board_debug_gpio_available(void) { return true; }
bool probex_board_voltage_matched_for_debug(void) { return true; }
bool probex_board_debug_pins_acquire(uint32_t hz) { return hz == active_hz; }
void probex_board_debug_pins_release(void) { active_hz = 0; }
void probex_board_debug_pins_clear_park(void) {}
bool probex_usb_protocol_reset_pending(void) { return false; }
bool tunnel_riscv_debug_stream_active(void) { return false; }
void riscv_debug_invalidate(void) {}
uint32_t probex_board_jtag_half_period_cycles(uint32_t hz) { return ob.cpu_clock_hz / (2U * hz); }
bool probex_board_jtag_clock_supported(uint32_t hz)
{
    return hz <= ob.jtag_max_clock_hz && hz % 1000000U == 0 &&
           (PROBEX_OB_JTAG_CLOCK_BITMAP & (1U << (hz / 1000000U)));
}

bool probex_wire_jtag_prepare(uint32_t hz)
{
    active_hz = hz;
    return probex_board_jtag_clock_supported(hz);
}

static bool clock_bit(bool tms, bool tdi)
{
    bool tdo = false;
    switch (state) {
    case JTAG_TAP_TEST_LOGIC_RESET:
        ir = RISCV_JTAG_IR_IDCODE;
        break;
    case JTAG_TAP_CAPTURE_IR:
        shift = 1;
        width = 5;
        shifted = 0;
        break;
    case JTAG_TAP_CAPTURE_DR:
        shifted = 0;
        switch (ir) {
        case 0x01: shift = IDCODE; width = 32; break;
        case 0x10: shift = DTMCS; width = 32; break;
        case 0x11: shift = 0; width = 41; break;
        case 0x1f: shift = 0; width = 1; break;
        default: assert(false);
        }
        break;
    case JTAG_TAP_SHIFT_IR:
    case JTAG_TAP_SHIFT_DR:
        ++shifted;
        tdo = shift & 1U;
        shift = (shift >> 1U) | ((uint64_t)tdi << (width - 1U));
        break;
    case JTAG_TAP_UPDATE_IR:
        ir = shift;
        if (shifted == 192U) {
            assert(ir == 0x1fU);
            ++ir_probes;
        } else {
            assert(shifted == 5U);
        }
        break;
    case JTAG_TAP_UPDATE_DR:
        if (ir == 0x10U || ir == 0x11U)
            assert(shift == 0); /* No reset or DMI operation during discovery. */
        if (ir == 0x11U) {
            assert(shifted == 96U);
            ++dmi_probes;
        }
        break;
    default: break;
    }
    state = jtag_tap_follow_tms(state, tms, 1);
    return tdo;
}

bool probex_board_jtag_clock_sample(bool tms, bool tdi, uint32_t half, uint32_t hz, bool *tdo)
{
    (void)half;
    assert(hz == active_hz);
    *tdo = clock_bit(tms, tdi);
    return true;
}

bool probex_board_jtag_repeat(bool tms, bool tdi, size_t count, uint32_t half, uint32_t hz)
{
    (void)half;
    assert(hz == active_hz);
    while (count--)
        clock_bit(tms, tdi);
    return true;
}

bool probex_board_jtag_execute(const uint8_t *cycles, uint8_t *tdo, size_t bits, uint32_t half, uint32_t hz)
{
    (void)half;
    assert(bits && bits <= 64 && hz == active_hz);
    memset(tdo, 0, (bits + 7U) / 8U);
    for (size_t i = 0; i < bits; ++i) {
        unsigned pair = cycles[i / 4U] >> (2U * (i % 4U));
        tdo[i / 8U] |= clock_bit(pair & 2U, pair & 1U) << (i % 8U);
    }
    return true;
}

bool probex_board_jtag_scan_dr_41_idle(const uint8_t tx[6], uint8_t rx[6], uint32_t idle,
                                       uint32_t half, uint32_t hz)
{
    (void)half;
    assert(hz == active_hz && state == JTAG_TAP_RUN_TEST_IDLE && ir == 0x11U);
    assert(idle == (hz == 30000000U ? 12U : hz == 25000000U ? 11U : 6U));
    assert(tx[0] == 1 && tx[4] == 0xf0 && !(tx[5] & 1U)); /* DMI read SBDATA0 */
    memset(rx, 0, 6);
    ++fast_frames;
    return true;
}

int main(void)
{
    const uint32_t rates[] = {1000000U, 25000000U, 30000000U};
    for (unsigned i = 0; i < sizeof(rates) / sizeof(rates[0]); ++i) {
        assert(debug_transport_configure(DEBUG_TRANSPORT_JTAG_GPIO, rates[i]) == PROBER_STATUS_OK);
        const debug_transport_status_t link = debug_transport_get_status();
        tunnel_reply_t reply;
        const uint8_t select[] = {0, 1, 5};
        const tunnel_frame_t empty = {0};
        const tunnel_frame_t explicit = {.body = select, .body_length = sizeof(select)};
        ir_probes = dmi_probes = fast_frames = 0;
        assert(handle_get_jtag_chain(&empty, &reply, link.generation, sizeof(reply.body)) == PROBER_STATUS_OK);
        assert(reply.opcode == 0x41 && reply.body_length == 22 && !reply.status);
        assert(memcmp(reply.body, (uint8_t[]){1, 5, 1, 1}, 4) == 0);
        assert(probex_load_le32(reply.body + 4) == link.generation && probex_load_le64(reply.body + 8) == 1);
        assert(probex_load_le32(reply.body + 16) == IDCODE && reply.body[20] == 5 && reply.body[21] == 1);
        for (unsigned manual = 0; manual < 2; ++manual) {
            assert(handle_get_interface_info(manual ? &explicit : &empty, &reply, link, sizeof(reply.body)) == PROBER_STATUS_OK);
            assert(reply.opcode == 1 && !reply.status && reply.body_length == 41);
            assert(reply.body[0] == 1 && reply.body[1] >= 32 && reply.body[2] == 1);
            assert(probex_load_le32(reply.body + 11) == IDCODE && probex_load_le32(reply.body + 15) == DTMCS);
            assert(!(probex_load_le32(reply.body + 25) & TUNNEL_RISCV_CAP1_GD32VF103_CHAIN));
            assert(probex_load_le32(reply.body + 25) & TUNNEL_RISCV_CAP1_GPCR_SOFT_RESET);
            assert(active_hz == rates[i] && dtm_fixed_dmi_scanner_eligible());
            assert(dtm_scan_dmi(1, 0x3c, 0, NULL, NULL, dtm_dmi_additional_idle_cycles()) == PROBER_STATUS_OK);
            assert(riscv_dtm_verify_target_presence(NULL) == PROBER_STATUS_OK);
        }
        assert(ir_probes == 5 && dmi_probes == 10 && fast_frames == 2);
        debug_transport_release();
        assert(!active_hz);
    }
    puts("PASS HPM5100EVK OB JTAG model: chain, attach, 41-bit DMI and presence at 1/25/30 MHz");
    return 0;
}
