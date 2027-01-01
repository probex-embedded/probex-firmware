/* SPDX-License-Identifier: BSD-3-Clause */
#include "board_hal.h"
#include "platform.h"
#include "probex_build_info.h"
#include "iap/iap.h"
#include "probex_pal.h"
#include "cdc_uart_bridge.h"
#include <string.h>

// Retain a host-verifiable identity in the linked application, after its vectors.
__attribute__((used, section(".ota_identity"))) static const char identity[] =
    "PX:ch32v317:19:" LAYOUT_ID ":" PROBER_FIRMWARE_VERSION;
const probex_board_info_t *probex_board_info(void)
{
    static const probex_board_info_t info = {
        .cpu_clock_hz = 144000000, .wch_transports_supported = true, .profile_id = 19};
    return &info;
}
void probex_board_init(void)
{
    if (!platform_init())
        for (;;) {
        }
    RCC_ClocksTypeDef clocks;
    RCC_GetClocksFreq(&clocks);
    if (clocks.HCLK_Frequency != probex_board_info()->cpu_clock_hz) {
        log_text("HCLK mismatch\r\n");
        NVIC_SystemReset();
    }
    SysTick->CNT = 0;
    SysTick->CMP = UINT64_MAX;
    SysTick->CTLR = 5;
    log_text("ProbeX CH32V317 144 MHz\r\n");
}
void probex_board_debug_log(const char *s)
{
    log_text(s);
}
void probex_board_mark_boot_success(void) {}
bool probex_board_poll(bool open)
{
    return false;
}
bool probex_board_cdc_tx_ready(bool open)
{
    return open;
}
probex_status_t probex_board_bootloader_status(probex_bootloader_t dest)
{
    return dest == PROBEX_BOOTLOADER_WCH_IAP ? PROBER_STATUS_OK : PROBER_STATUS_UNAVAILABLE;
}
probex_status_t probex_board_enter_bootloader(probex_bootloader_t dest)
{
    if (dest != PROBEX_BOOTLOADER_WCH_IAP)
        return PROBER_STATUS_UNAVAILABLE;
    probex_board_debug_pins_release();
    cdc_uart_bridge_reset();
    uint32_t irq = probex_pal_irq_lock();
    cdc_uart_set_enabled(false);
    if (request_iap())
        NVIC_SystemReset();
    cdc_uart_set_enabled(true);
    probex_pal_irq_unlock(irq);
    log_text("IAP request failed\r\n");
    return PROBER_STATUS_IO_FAULT;
}
void probex_status_led_init(void) {}
void probex_status_led_poll(void) {}
bool probex_board_get_voltage_status(probex_board_voltage_status_t *out)
{
    return false;
}
probex_voltage_preset_t probex_board_get_voltage_preset(void)
{
    return 0;
}
probex_status_t probex_board_set_voltage_preset(probex_voltage_preset_t p, bool *r)
{
    return PROBER_STATUS_UNAVAILABLE;
}
bool probex_board_voltage_matched_for_debug(void)
{
    return true;
}
bool probex_board_target_reset(uint8_t op, bool *a)
{
    return false;
}
void probex_board_target_reset_release(void) {}
// The generic GPIO backend is four-wire JTAG. WCH has its own lease.
bool probex_board_debug_gpio_available(void)
{
    return false;
}
bool probex_board_debug_pins_acquire(uint32_t hz)
{
    return false;
}
void probex_board_debug_pins_clear_park(void) {}
void probex_board_debug_pins_park(void)
{
    probex_board_debug_pins_release();
}
void probex_board_debug_pins_emergency_disable(void)
{
    probex_board_debug_pins_release();
}
bool probex_board_jtag_clock_supported(uint32_t hz)
{
    return false;
}
void probex_board_jtag_get_supported_frequency_bitmap(uint32_t w[4])
{
    memset(w, 0, 16);
}
uint32_t probex_board_jtag_half_period_cycles(uint32_t hz)
{
    return 0;
}
bool probex_board_jtag_clock_sample(bool a, bool b, uint32_t c, uint32_t d, bool *e)
{
    return false;
}
bool probex_board_jtag_repeat(bool a, bool b, size_t n, uint32_t c, uint32_t d)
{
    return false;
}
bool probex_board_jtag_execute(const uint8_t *a, uint8_t *b, size_t n, uint32_t c, uint32_t d)
{
    return false;
}
bool probex_board_jtag_scan_dr_41_idle(const uint8_t a[6], uint8_t b[6], uint32_t i, uint32_t c, uint32_t d)
{
    return false;
}
bool probex_board_jtag_bind_dmi_stream_backend(uint32_t hz, jtag_dmi_stream_backend_t *b)
{
    return false;
}
bool probex_wire_jtag_prepare(uint32_t hz)
{
    return false;
}
