/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "probex_memory.h"
#include "probex_stream.h"
#include "scan_overlay.h"
#ifdef PROBEX_COMPACT_ILM
#include "board_hal.h"
#include "jtag_gpio.h"
#endif

uint8_t __scan_overlay_start[4];
const uint8_t first_image[4] = {1, 2, 3, 4};
const uint8_t second_image[4] = {5, 6, 7, 8};
const uint8_t third_image[4] = {9, 10, 11, 12};

#define IMAGE(section, storage, length) \
    __asm__(".global __load_start_" #section "\n" \
            ".global __load_stop_" #section "\n" \
            ".set __load_start_" #section ", " #storage "\n" \
            ".set __load_stop_" #section ", " #storage " + " #length)
IMAGE(scan_arm_swd_6, first_image, 4);
IMAGE(scan_arm_swd_9, third_image, 4);
IMAGE(scan_arm_jtag_9, second_image, 4);
IMAGE(scan_arm_swd, first_image, 0);
IMAGE(scan_arm_jtag, first_image, 0);
IMAGE(scan_riscv, first_image, 0);
IMAGE(scan_cjtag, first_image, 0);
#ifdef PROBEX_WIRE_OVERLAY
uint8_t __wire_start[4];
static unsigned wire_copies;
IMAGE(wire_arm_swd, first_image, 4);
IMAGE(wire_arm_jtag, second_image, 4);
IMAGE(wire_cjtag, third_image, 4);
IMAGE(wire_wch_sdi, first_image, 4);
IMAGE(wire_wch_rvswd, second_image, 4);
IMAGE(scan_wch_sdi, first_image, 0);
#else
IMAGE(scan_wch_sdi, first_image, 4);
#endif
IMAGE(scan_arm_jtag_6, third_image, 4);
IMAGE(scan_wch_rvswd_9, first_image, 4);
IMAGE(scan_wch_rvswd, first_image, 0);
#undef IMAGE

static bool hardware_active;
static bool stream_active;
static unsigned copies;

bool probex_hpm_sampling_irq_active(void)
{
    return hardware_active;
}

bool probex_stream_is_active(void)
{
    return stream_active;
}

void *probex_memcpy(void *dst, const void *src, size_t size)
{
#ifdef PROBEX_ENGINE_OVERLAY
    if (dst == __engine_overlay_start) {
        assert(!debug_engine_enter(DEBUG_ENGINE_ARM));
        assert(!debug_engine_enter(DEBUG_ENGINE_RISCV));
    }
#endif
#ifdef PROBEX_WIRE_OVERLAY
    if (dst == __wire_start) {
        ++wire_copies;
        return memcpy(dst, src, size);
    }
#endif
    ++copies;
    return memcpy(dst, src, size);
}

#ifdef PROBEX_COMPACT_ILM
static bool ir_success;
static uint32_t current_hz;

bool probex_board_debug_gpio_available(void) { return true; }
bool probex_board_debug_pins_acquire(uint32_t hz) { return current_hz == hz; }
bool probex_board_jtag_clock_supported(uint32_t hz) { return hz == 20000000U || hz == 30000000U; }
uint32_t probex_board_jtag_half_period_cycles(uint32_t hz) { return 180000000U / hz; }

bool probex_wire_jtag_prepare(uint32_t hz)
{
    if (!probex_board_jtag_clock_supported(hz) ||
        !scan_overlay_select_rate(SCAN_OVERLAY_ARM_JTAG, probex_board_jtag_half_period_cycles(hz)))
        return false;
    current_hz = hz;
    return true;
}

bool probex_board_jtag_execute(const uint8_t *cycles, uint8_t *tdo, size_t bits, uint32_t half, uint32_t hz)
{
    (void)half;
    assert(cycles && bits == 11U && hz == 20000000U && current_hz == hz);
    assert(memcmp(__scan_overlay_start, second_image, 4U) == 0);
    tdo[0] = tdo[1] = 0U;
    return ir_success;
}
#endif

int main(void)
{
    assert(!scan_overlay_select(SCAN_OVERLAY_COUNT));
#ifdef PROBEX_OB_FGPIO_PACED
    assert(scan_overlay_select_rate(SCAN_OVERLAY_ARM_JTAG, 9U));
    assert(!scan_overlay_select_rate(SCAN_OVERLAY_SWD, 6U));
    assert(!scan_overlay_select(SCAN_OVERLAY_WCH_SDI));
    assert(!scan_overlay_select_rate(SCAN_OVERLAY_WCH_RVSWD, 9U));
    stream_active = true;
    assert(!scan_overlay_select(SCAN_OVERLAY_CJTAG));
    assert(copies == 1U && wire_copies == 1U);
    stream_active = false;
    assert(scan_overlay_select(SCAN_OVERLAY_CJTAG));
    assert(!memcmp(__wire_start, third_image, 4));
    assert(scan_overlay_select_rate(SCAN_OVERLAY_ARM_JTAG, 6U));
    assert(!memcmp(__wire_start, second_image, 4));
    assert(!memcmp(__scan_overlay_start, third_image, 4));
    assert(copies == 2U && wire_copies == 3U);
    return 0;
#endif
    assert(scan_overlay_select_rate(SCAN_OVERLAY_SWD, 6U));
    assert(copies == 1U && memcmp(__scan_overlay_start, first_image, 4U) == 0);

#ifdef PROBEX_WIRE_OVERLAY
    assert(wire_copies == 1U && !memcmp(__wire_start, first_image, 4));
#endif
    hardware_active = true;
    assert(scan_overlay_select_rate(SCAN_OVERLAY_SWD, 6U));
    assert(!scan_overlay_select_rate(SCAN_OVERLAY_SWD, 9U));
    assert(!scan_overlay_select_rate(SCAN_OVERLAY_ARM_JTAG, 9U));
#ifdef PROBEX_WIRE_OVERLAY
    assert(!scan_overlay_select(SCAN_OVERLAY_CJTAG));
#endif
    hardware_active = false;
    stream_active = true;
    assert(!scan_overlay_select_rate(SCAN_OVERLAY_ARM_JTAG, 9U));
    assert(copies == 1U && memcmp(__scan_overlay_start, first_image, 4U) == 0);

#ifdef PROBEX_WIRE_OVERLAY
    assert(!scan_overlay_select(SCAN_OVERLAY_WCH_SDI));
    assert(wire_copies == 1U && !memcmp(__wire_start, first_image, 4));
#endif
    stream_active = false;
    assert(scan_overlay_select_rate(SCAN_OVERLAY_SWD, 9U));
#ifdef PROBEX_WIRE_OVERLAY
    assert(wire_copies == 1U);
    assert(!scan_overlay_select_rate(SCAN_OVERLAY_ARM_JTAG, 99U));
    assert(!scan_overlay_select(SCAN_OVERLAY_RISCV));
    assert(wire_copies == 1U);
#endif
    assert(copies == 2U && memcmp(__scan_overlay_start, third_image, 4U) == 0);
    assert(scan_overlay_select_rate(SCAN_OVERLAY_ARM_JTAG, 9U));
    assert(copies == 3U && memcmp(__scan_overlay_start, second_image, 4U) == 0);
    assert(!scan_overlay_select_rate(SCAN_OVERLAY_ARM_JTAG, 99U));
    assert(scan_overlay_select(SCAN_OVERLAY_SWD));
    assert(copies == 3U);

#ifdef PROBEX_COMPACT_ILM
    assert(scan_overlay_select_rate(SCAN_OVERLAY_CJTAG, 30U));
    assert(scan_overlay_select_rate(SCAN_OVERLAY_CJTAG, 36U));
    assert(!scan_overlay_select_rate(SCAN_OVERLAY_CJTAG, 31U));
    assert(scan_overlay_select_rate(SCAN_OVERLAY_ARM_JTAG, 9U));
#ifdef PROBEX_WIRE_OVERLAY
    assert(wire_copies == 5U && !memcmp(__wire_start, second_image, 4));
    assert(copies == 4U);
#else
    assert(copies == 3U);  /* A resident loop does not evict the last image. */
#endif

    assert(jtag_gpio_acquire(30000000U, false));
    jtag_gpio_set_compatibility_shifts(true);
    unsigned before = copies;
    for (unsigned i = 0; i < 2; ++i) {
        ir_success = i != 0;
        assert(jtag_gpio_scan_ir_5(1U, NULL) == ir_success);
        assert(current_hz == 30000000U && copies == before + 2U);
        assert(memcmp(__scan_overlay_start, third_image, 4U) == 0);
        before = copies;
    }
    stream_active = true;
    assert(!jtag_gpio_scan_ir_5(1U, NULL));
    assert(current_hz == 30000000U && copies == before);
    stream_active = false;
#endif
#ifdef PROBEX_WIRE_OVERLAY
    const unsigned before_sdi = wire_copies;
#endif
    assert(scan_overlay_select(SCAN_OVERLAY_WCH_SDI));
    unsigned after_sdi = copies;
    assert(scan_overlay_select_rate(SCAN_OVERLAY_WCH_RVSWD, 9U));
    assert(copies == after_sdi + 1U);
    assert(scan_overlay_select_rate(SCAN_OVERLAY_SWD, 9U));
    assert(copies == after_sdi + 2U);
#ifdef PROBEX_WIRE_OVERLAY
    assert(wire_copies == before_sdi + 3U && !memcmp(__wire_start, first_image, 4));
#endif
}
