// SPDX-License-Identifier: BSD-3-Clause
#include <stdlib.h>
#include "board_hal.h"
#include "probex_usb.h"
#include "debug_transport.h"
#include "tunnel_reset.h"
#include "arm_dap.h"
#include "arm_jtag.h"
#include "tunnel_jtag.h"
#include "probex_pal.h"
#include "cdc_uart_bridge.h"

uint32_t probex_pal_timer_hz(void) { return 1000000U; }
bool probex_usb_take_vendor_tx_abandoned(void) { return false; }
void probex_board_target_reset_release(void) {}
void probex_board_debug_pins_clear_park(void) {}
void debug_transport_init(void) {}
void debug_transport_release(void) {}
/* No target-side RISC-V reset transaction is in progress. USB session
 * reset is handled by tunnel_control.c and tunnel_dispatch.c. */
void tunnel_reset_abandon(void) {}
void tunnel_reset_poll(void) {}
void tunnel_reset_takeover(const tunnel_frame_t *r) { (void)r; }
bool tunnel_reset_request_allowed(const tunnel_frame_t *r) { (void)r; return true; }
void arm_dap_close_batch(void) {}
void arm_dap_release_batch(void) {}
void arm_jtag_forget(void) {}
void arm_dap_finish_batch(void) {}

/* Unused board and transport branches still linked by the control switch.
 * An unexpected call must fail the test rather than emulate a device. */
bool arm_dap_read_batch_matches(uint32_t hz, uint8_t ap) { (void)hz; (void)ap; abort(); }
bool arm_jtag_active(void) { abort(); }
bool probex_board_voltage_matched_for_debug(void) { abort(); }
void probex_board_debug_pins_release(void) { abort(); }
void probex_swd_stop(void) { abort(); }
bool probex_board_swj_pins(bool j, uint8_t out, uint8_t select, uint8_t *sample)
{
    (void)j; (void)out; (void)select; (void)sample; abort();
}
probex_status_t tunnel_jtag_handle(probex_session_t *s, const tunnel_frame_t *r, tunnel_reply_t *out)
{
    (void)s; (void)r; (void)out; abort();
}
void probex_usb_get_diagnostics(probex_usb_diagnostics_t *d) { (void)d; abort(); }
bool probex_pal_fault_read(uint32_t *cause, uint32_t *pc, uint32_t *value, bool clear)
{
    (void)cause; (void)pc; (void)value; (void)clear; abort();
}
probex_status_t probex_board_bootloader_status(probex_bootloader_t dest) { (void)dest; abort(); }
void cdc_uart_bridge_get_stats(cdc_uart_bridge_stats_t *stats) { (void)stats; abort(); }
debug_transport_status_t debug_transport_get_status(void) { abort(); }
bool debug_transport_type_available(debug_transport_type_t type) { (void)type; abort(); }
probex_status_t debug_transport_configure(debug_transport_type_t type, uint32_t hz)
{
    (void)type; (void)hz; abort();
}
probex_status_t debug_transport_configure_rvswd(uint32_t hz, bool long_frame)
{
    (void)hz; (void)long_frame; abort();
}
void debug_transport_get_supported_frequency_bitmap(debug_transport_type_t type, uint32_t words[4])
{
    (void)type; (void)words; abort();
}
bool probex_board_get_voltage_status(probex_board_voltage_status_t *status) { (void)status; abort(); }
probex_voltage_preset_t probex_board_get_voltage_preset(void) { abort(); }
probex_status_t probex_board_set_voltage_preset(probex_voltage_preset_t preset, bool *reconnect)
{
    (void)preset; (void)reconnect; abort();
}
