/* SPDX-License-Identifier: BSD-3-Clause */
#include "board_hal.h"
#include "platform.h"
#include "probex_build_info.h"
#include "layout.h"
#include "probex_pal.h"
#include "cdc_uart_bridge.h"
#include <string.h>

// Retain a host-verifiable identity in the linked application, after its vectors.
__attribute__((used, section(".ota_identity"))) static const char identity[] =
    "PX:wchlinke:20:" LAYOUT_ID ":" PROBER_FIRMWARE_VERSION;
const probex_board_info_t *probex_board_info(void)
{
    static const probex_board_info_t info = {
        .cpu_clock_hz = 144000000, .wch_transports_supported = true, .profile_id = 20};
    return &info;
}
void probex_board_init(void)
{
    if (!platform_init())
        for (;;) {
        }
    RCC_ClocksTypeDef clocks;
    RCC_GetClocksFreq(&clocks);
    if (clocks.HCLK_Frequency != probex_board_info()->cpu_clock_hz)
        NVIC_SystemReset();
    SysTick->CNT = 0;
    SysTick->CMP = UINT64_MAX;
    SysTick->CTLR = 5;
}
void probex_board_debug_log(const char *s)
{
    log_text(s);
}
void probex_board_mark_boot_success(void) {}
bool probex_board_poll(bool open)
{
    (void)open;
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
// Preserve the factory WCH-LinkE IAP bootloader: RMW the 256 B config page at
// 0x08037F00 to set the IAP flag byte (0x08037F0D = 0xA5) while keeping all
// other 255 bytes intact. Divide HCLK by 2 (72 MHz -> 36 MHz Flash clock <= 60 MHz)
// while accessing non-zero-wait extended Flash per CH32V30x errata.
static bool wchlinke_request_factory_iap(void)
{
    uint32_t page[64];
    const volatile uint32_t *cfg = (const volatile uint32_t *)META_BASE;
    RCC_HCLKConfig(RCC_SYSCLK_Div2);
    __asm__ volatile("fence; nop; nop; nop; nop");
    for (unsigned i = 0; i < 64U; ++i)
        page[i] = cfg[i];
    uint8_t *b = (uint8_t *)page;
    bool ok = false;
    if (b[8] == '@' && b[9] == 'W' && b[10] == 'C' && b[11] == 'H') {
        b[13] = 0xA5U;
        FLASH_ClearFlag(FLASH_FLAG_EOP | FLASH_FLAG_WRPRTERR);
        if (FLASH_ROM_ERASE(META_BASE, sizeof page) == FLASH_COMPLETE &&
            FLASH_ROM_WRITE(META_BASE, page, sizeof page) == FLASH_COMPLETE) {
            ok = true;
            for (unsigned i = 0; i < 64U; ++i) {
                if (cfg[i] != page[i]) {
                    ok = false;
                    break;
                }
            }
        }
    }
    RCC_HCLKConfig(RCC_SYSCLK_Div1);
    __asm__ volatile("fence; nop; nop; nop; nop");
    return ok;
}
probex_status_t probex_board_enter_bootloader(probex_bootloader_t dest)
{
    if (dest != PROBEX_BOOTLOADER_WCH_IAP)
        return PROBER_STATUS_UNAVAILABLE;
    probex_board_debug_pins_release();
    cdc_uart_bridge_reset();
    uint32_t irq = probex_pal_irq_lock();
    cdc_uart_set_enabled(false);
    if (wchlinke_request_factory_iap())
        NVIC_SystemReset();
    cdc_uart_set_enabled(true);
    probex_pal_irq_unlock(irq);
    return PROBER_STATUS_IO_FAULT;
}
void probex_status_led_init(void) {}
void probex_status_led_poll(void) {}
bool probex_board_get_voltage_status(probex_board_voltage_status_t *out)
{
    (void)out;
    return false;
}
probex_voltage_preset_t probex_board_get_voltage_preset(void)
{
    return 0;
}
probex_status_t probex_board_set_voltage_preset(probex_voltage_preset_t p, bool *r)
{
    (void)p;
    (void)r;
    return PROBER_STATUS_UNAVAILABLE;
}
bool probex_board_voltage_matched_for_debug(void)
{
    return true;
}
bool probex_board_target_reset(uint8_t op, bool *a)
{
    (void)op;
    (void)a;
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
    (void)hz;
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
    (void)hz;
    return false;
}
void probex_board_jtag_get_supported_frequency_bitmap(uint32_t w[4])
{
    memset(w, 0, 16);
}
uint32_t probex_board_jtag_half_period_cycles(uint32_t hz)
{
    (void)hz;
    return 0;
}
bool probex_board_jtag_clock_sample(bool a, bool b, uint32_t c, uint32_t d, bool *e)
{
    (void)a;
    (void)b;
    (void)c;
    (void)d;
    (void)e;
    return false;
}
bool probex_board_jtag_repeat(bool a, bool b, size_t n, uint32_t c, uint32_t d)
{
    (void)a;
    (void)b;
    (void)n;
    (void)c;
    (void)d;
    return false;
}
bool probex_board_jtag_execute(const uint8_t *a, uint8_t *b, size_t n, uint32_t c, uint32_t d)
{
    (void)a;
    (void)b;
    (void)n;
    (void)c;
    (void)d;
    return false;
}
bool probex_board_jtag_scan_dr_41_idle(const uint8_t a[6], uint8_t b[6], uint32_t i, uint32_t c, uint32_t d)
{
    (void)a;
    (void)b;
    (void)i;
    (void)c;
    (void)d;
    return false;
}
bool probex_board_jtag_bind_dmi_stream_backend(uint32_t hz, jtag_dmi_stream_backend_t *b)
{
    (void)hz;
    (void)b;
    return false;
}
bool probex_wire_jtag_prepare(uint32_t hz)
{
    (void)hz;
    return false;
}
