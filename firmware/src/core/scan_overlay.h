/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef PROBEX_SCAN_OVERLAY_H
#define PROBEX_SCAN_OVERLAY_H

#include <stdbool.h>

#ifdef PROBEX_ENGINE_OVERLAY
typedef enum {
    DEBUG_ENGINE_ARM,
    DEBUG_ENGINE_RISCV,
    DEBUG_ENGINE_COUNT
} debug_engine_t;

/** Pin the requested debug engine until the foreground handler returns.
 * @param[in] engine Upper-layer instruction image.
 * @return False if a request or active sampler prevents selection.
 */
bool debug_engine_enter(debug_engine_t engine);
/** Release the foreground pin. Active streams retain their image. */
void debug_engine_leave(void);
#endif

/* Scan overlay profiles share one ILM window (OVERLAY __scan_overlay_start in flash_xip.ld). */
typedef enum {
    SCAN_OVERLAY_SWD = 0,
    SCAN_OVERLAY_ARM_JTAG,
    SCAN_OVERLAY_RISCV,
    SCAN_OVERLAY_CJTAG,
    SCAN_OVERLAY_WCH_SDI,
    SCAN_OVERLAY_WCH_RVSWD,
    SCAN_OVERLAY_COUNT,
} scan_overlay_t;

#ifndef PROBEX_USE_SCAN_OVERLAY
#define PROBEX_USE_SCAN_OVERLAY 0
#endif

#ifndef PROBEX_SCAN_OVERLAY_ENABLED
#if PROBEX_USE_SCAN_OVERLAY && defined(__riscv)
#define PROBEX_SCAN_OVERLAY_ENABLED 1
#else
#define PROBEX_SCAN_OVERLAY_ENABLED 0
#endif
#endif

#ifdef PROBEX_DAP_ILM_TAIL
/** Load the permanent DAP helpers before any stream or USB transaction. */
void scan_overlay_init_resident_dap(void);
#endif

#if PROBEX_SCAN_OVERLAY_ENABLED
/** Select a scan image before arming the debug transport.
 * @param[in] profile Scan protocol.
 * @param[in] half CPU cycles per half-period, or zero for the generic path.
 * @return True if the requested path is ready to execute.
 */
bool scan_overlay_select_rate(scan_overlay_t profile, unsigned half);
#else
static inline bool scan_overlay_select_rate(scan_overlay_t profile, unsigned half)
{
    (void)profile;
    (void)half;
    return true;
}
#endif

static inline bool scan_overlay_select(scan_overlay_t profile)
{
    return scan_overlay_select_rate(profile, 0U);
}

#define PROBEX_SCAN_STRINGIFY_(value) #value
#define PROBEX_SCAN_STRINGIFY(value) PROBEX_SCAN_STRINGIFY_(value)
#if PROBEX_USE_SCAN_OVERLAY && defined(__riscv)
#define PROBEX_SCAN_RATE_OVERLAY(profile, half) \
    __attribute__((section(".scan_overlay." #profile "." PROBEX_SCAN_STRINGIFY(half))))
#define PROBEX_SCAN_OVERLAY(profile) __attribute__((section(".scan_overlay." #profile)))
/* The shared RVSWD frame calls the selected kernels and stays in ILM
 * even on boards with foreground command handlers in Flash. */
#define PROBEX_WCH_SHARED_RAMFUNC PROBER_DEBUG_RAMFUNC
#else
#define PROBEX_SCAN_OVERLAY(profile)
#define PROBEX_SCAN_RATE_OVERLAY(profile, half)
#define PROBEX_WCH_SHARED_RAMFUNC
#endif

#if PROBEX_USE_SCAN_OVERLAY && defined(__riscv) && !defined(PROBEX_SCAN_SHARED_XIP)
#define PROBEX_SCAN_SHARED_RAMFUNC PROBER_DEBUG_RAMFUNC
#else
#define PROBEX_SCAN_SHARED_RAMFUNC
#endif

/* Keep the original section on boards without a per-interface slot. */
#ifdef PROBEX_WIRE_OVERLAY
#define PROBEX_WIRE_FUNC(profile, fallback) __attribute__((section(".wire." #profile), noinline))
#else
#define PROBEX_WIRE_FUNC(profile, fallback) fallback
#endif

#define PROBEX_WCH_SCAN_OVERLAY(profile) PROBEX_SCAN_OVERLAY(profile)
#define PROBEX_WCH_RATE_OVERLAY(profile, half) PROBEX_SCAN_RATE_OVERLAY(profile, half)

#endif
