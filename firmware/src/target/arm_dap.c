/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "arm_dap.h"

#if PROBEX_ENABLE_ARM
#include "arm_jtag.h"
#include "debug_transport.h"

#include "board_hal.h"
#include "probex_layout.h"
#include "probex_memory.h"
#include "probex_pal.h"
#include "probex_usb.h"

/* Keep the common DAP path resident on compact HPM probes. The linker
 * places these routines separately from the scan images that can change
 * while the probe switches protocol or clock. */
#if defined(PROBEX_DAP_ILM_TAIL) || defined(PROBEX_DAP_ILM_SHARED)
#define DAP_RESIDENT(name) __attribute__((section(".dap_ilm." #name)))
#define DAP_XIP_HELPER __attribute__((noinline))
#else
#define DAP_RESIDENT(name)
#define DAP_XIP_HELPER
#endif

/* SWD request fields APnDP, RnW and A[3:2]. */
#define DP_ABORT_W 0x00U
#define DP_DPIDR_R 0x02U
#define DP_SELECT_W 0x08U
#define DP_CTRL_STAT_W 0x04U
#define DP_CTRL_STAT_R 0x06U
#define DP_RDBUFF_R 0x0eU
#define DP_STICKY_ERRORS 0xb2U
#define DP_KNOWN_TARGET_ERRORS 0x30U
#define DP_CTRL_SETTINGS 0x55ffff0dU
#define DP_ABORT_DAPABORT 0x01U
#define DP_ABORT_CLEAR_STICKY 0x1eU
#define DAP_ACK_OK 1U
#define DAP_ACK_WAIT 2U
#define DAP_ACK_FAULT 4U
#define SWD_CTRL_ORUNDETECT 0x01U
#define SWD_REQ_ORUNDETECT 0x10U
#define AP_CSW_R 0x03U
#define AP_CSW_W 0x01U
#define AP_TAR_W 0x05U
#define AP_BD1_W 0x05U /* APBANKSEL = 1 */
#define AP_TAR_HIGH_W 0x09U
#define AP_TAR_HIGH_R 0x0bU
#define AP_DRW_R 0x0fU
#define AP_DRW_W 0x0dU
#define AP_CFG_R 0x07U
#define AP_IDR_R 0x0fU
#define AP_CFG_LONG_ADDRESS 0x02U
#define AP_CFG_LARGE_DATA 0x04U
#define MEM_AP_TAR_WINDOW_BYTES 1024U
#define MEM_AP_BURST_WORDS 64U
#define MEM_AP_FAST_SWD_MIN_HZ 8000000U

/* A failed extended access can leave an AP's high TAR word active. Track
 * conservatively by index across targets until the debugger is restarted. */
static uint32_t s_tar_high_dirty[8];

/* The wire backend reports only sampled invalid responses. A transport
 * cancellation, parity error, WAIT or FAULT must never synthesize an ACK. */
PROBER_NONCACHEABLE_BSS(4) arm_swd_error_t g_arm_swd_error;

PROBER_DEBUG_RAMFUNC
void arm_dap_protocol_error(uint8_t request, uint8_t ack)
{
    if (!g_arm_swd_error.sampled)
        g_arm_swd_error = (arm_swd_error_t){.request = request, .ack = ack, .sampled = true};
}

bool arm_dap_tar_high_needs_clear(uint8_t ap)
{
    return (s_tar_high_dirty[ap / 32U] & (1U << (ap % 32U))) != 0U;
}

static void mark_tar_high_dirty(uint8_t ap)
{
    s_tar_high_dirty[ap / 32U] |= 1U << (ap % 32U);
}

static probex_status_t batch_safety(void)
{
    if (probex_usb_protocol_reset_pending())
        return PROBER_STATUS_CANCELLED;
    if (!probex_board_voltage_matched_for_debug())
        return PROBER_STATUS_SAFETY_INTERLOCK;
    return PROBER_STATUS_OK;
}

static probex_status_t batch_swd_word(uint8_t request, uint32_t *value, uint8_t *ack, bool *confirmed_fault,
                                      uint8_t *retries, bool managed)
{
    *ack = 0U;
    probex_status_t status = batch_safety();
    if (status != PROBER_STATUS_OK)
        return status;
#ifdef PROBEX_SWD_MANAGED
    const bool valid = managed && !(request & SWD_REQ_ORUNDETECT) && PROBEX_SWD_MONITOR_ACTIVE()
        ? PROBEX_SWD_MANAGED(request, value, ack) : probex_swd_exchange(request, value, ack, retries);
#else
    (void)managed;
    const bool valid = probex_swd_exchange(request, value, ack, retries);
#endif
    status = batch_safety();
    if (status != PROBER_STATUS_OK) {
        *ack = 0U;
        return status;
    }
    if (!valid)
        return PROBER_STATUS_IO_FAULT;
    if (confirmed_fault)
        *confirmed_fault = *ack == DAP_ACK_FAULT;
    if (*ack == DAP_ACK_OK)
        return PROBER_STATUS_OK;
    return *ack == DAP_ACK_WAIT ? PROBER_STATUS_BUSY : PROBER_STATUS_IO_FAULT;
}

probex_status_t arm_dap_batch_word(uint8_t request, uint32_t *value, uint8_t *ack)
{
    return batch_swd_word(request, value, ack, NULL, NULL, false);
}

typedef struct batch_access {
    bool jtag;
    bool confirmed_fault;
    bool wait_aborted;
    bool swd_timing_known;
    bool swd_overrun;
    uint8_t ack;
    probex_status_t status;
    uint32_t ctrl_stat;
    arm_dap_diag_t *diag;
    uint8_t bank, retries, posted;
    bool restoring, generic_ap, managed;
} batch_access_t;

enum {
    STAGE_DP = 1, STAGE_SELECT, STAGE_CTRL, STAGE_AP, STAGE_IDR, STAGE_CFG,
    STAGE_CSW, STAGE_TAR, STAGE_TAR_HIGH, STAGE_DRW, STAGE_RDBUFF, STAGE_STICKY, STAGE_ABORT
};

static uint8_t wire_stage(const batch_access_t *access, uint8_t request)
{
    if (!(request & 1U)) {
        switch (request) {
        case DP_SELECT_W: return STAGE_SELECT;
        case DP_CTRL_STAT_R: return STAGE_CTRL;
        case DP_RDBUFF_R: return STAGE_RDBUFF;
        case DP_ABORT_W: return STAGE_ABORT;
        default: return STAGE_DP;
        }
    }
    if (access->generic_ap)
        return STAGE_AP;
    switch (access->bank | (request & 12U)) {
    case 0xfcU: return STAGE_IDR;
    case 0xf4U: return STAGE_CFG;
    case 0U: return STAGE_CSW;
    case 4U: return STAGE_TAR;
    case 8U: return STAGE_TAR_HIGH;
    case 12U: return STAGE_DRW;
    default: return STAGE_AP;
    }
}

static void record_failure(batch_access_t *access, uint8_t request, uint8_t stage)
{
    arm_dap_diag_t *d = access->diag;
    if (!d)
        return;
    if (access->restoring)
        d->restore_status = access->status;
    if (!d->stage) {
        d->stage = stage == STAGE_RDBUFF ? stage | (access->posted << 4U) : stage;
        d->request = request;
        d->ack = access->ack;
        d->retries = access->retries;
        d->status = access->status;
    } else if (!d->cleanup_stage) {
        d->cleanup_stage = stage;
        d->cleanup_status = access->status;
        d->cleanup_ack = access->ack;
    }
}

static bool pending_ap_request(uint8_t request)
{
    return (request & 1U) || (request & 0x0fU) == DP_RDBUFF_R;
}

/* Keep the terminal WAIT cleanup out of the per-transfer path. */
DAP_XIP_HELPER
static probex_status_t abort_pending_ap(uint8_t flags, arm_dap_diag_t *diag)
{
    uint32_t abort = DP_ABORT_DAPABORT | DP_ABORT_CLEAR_STICKY;
    uint8_t ack;
    const uint8_t dp = DP_ABORT_W | (flags & SWD_REQ_ORUNDETECT);
    const probex_status_t status = batch_swd_word(dp, &abort, &ack, NULL, NULL, false);
    if (diag && diag->abort_status == UINT8_MAX) {
        diag->abort_status = status;
        diag->abort_ack = ack;
    } else if (diag && diag->version == 2U) {
        /* The first abort released the AP for CSW restoration. A WAIT
         * during restoration has a separate, terminal abort outcome. */
        diag->abort_ack |= status == PROBER_STATUS_OK ? 0xc0U : 0x80U;
    }
    return status;
}

/* JTAG has its own completion and fault rules. Keep it in XIP on
 * compact probes, as before, without charging the SWD path for both. */
DAP_XIP_HELPER
static bool batch_jtag_word(batch_access_t *access, uint8_t request, uint32_t *value)
{
    access->status = batch_safety();
    if (access->status != PROBER_STATUS_OK)
        return false;
    const probex_status_t wire = arm_jtag_batch_word(request, value, &access->confirmed_fault);
    access->status = batch_safety();
    if (access->status == PROBER_STATUS_OK) {
        access->status = wire;
        if (wire == PROBER_STATUS_OK)
            access->ack = DAP_ACK_OK;
        else if (access->confirmed_fault && (request & 1U))
            access->ack = DAP_ACK_FAULT;
        else
            access->confirmed_fault = false;
    } else {
        access->confirmed_fault = false;
    }
    return access->status == PROBER_STATUS_OK;
}

DAP_RESIDENT(batch_word)
static bool batch_word(batch_access_t *access, uint8_t request, uint32_t *value)
{
    access->confirmed_fault = false;
    access->ack = 0U;
    if (access->jtag)
        return batch_jtag_word(access, request, value);

    const uint8_t flags = request | (access->swd_overrun ? SWD_REQ_ORUNDETECT : 0U);
    access->retries = UINT8_MAX;
    access->status = batch_swd_word(flags, value, &access->ack, &access->confirmed_fault,
                                    access->diag ? &access->retries : NULL, access->managed && !access->diag);
    if (access->diag) {
        if (access->status != PROBER_STATUS_OK)
            record_failure(access, flags, wire_stage(access, request));
        else if (request & 1U)
            access->posted = wire_stage(access, request);
        else if (request == DP_SELECT_W)
            access->bank = *value & 0xf0U;
    }
    /* A terminal WAIT may leave an AP operation pending across SELECT.
     * Only terminate managed AP traffic, never raw scripts or JTAG.
     * Keep the failed receipt and never replay the original request. */
    if (access->status == PROBER_STATUS_BUSY && access->ack == DAP_ACK_WAIT &&
        pending_ap_request(request)) {
        const probex_status_t status = abort_pending_ap(flags, access->diag);
        access->wait_aborted = status == PROBER_STATUS_OK;
        if (!access->wait_aborted)
            access->status = status;
    }
    return access->status == PROBER_STATUS_OK;
}

static bool batch_write(batch_access_t *access, uint8_t request, uint32_t value)
{
    return batch_word(access, request, &value);
}

DAP_RESIDENT(batch_complete_ap)
static bool batch_complete_ap(batch_access_t *access, uint32_t *value)
{
    /* JTAG word() polls completion for the operation that it just submitted. */
    return access->jtag || batch_word(access, DP_RDBUFF_R, value);
}

static bool batch_read_swd_timing(batch_access_t *access)
{
    if (access->jtag)
        return true;
    uint32_t status = 0U;
    if (!batch_word(access, DP_CTRL_STAT_R, &status))
        return false;
    access->swd_timing_known = true;
    access->swd_overrun = (status & SWD_CTRL_ORUNDETECT) != 0U;
    return true;
}

DAP_RESIDENT(batch_check_status)
static bool batch_check_status(batch_access_t *access)
{
    uint32_t ctrl_stat = 0U;
    if (!batch_word(access, DP_CTRL_STAT_R, &ctrl_stat))
        return false;
    const uint32_t sticky = ctrl_stat & DP_STICKY_ERRORS;
    if (sticky == 0U)
        return true;
    access->status = PROBER_STATUS_IO_FAULT;
    /* Capture the sampled ACK before synthesizing a logical FAULT. */
    record_failure(access, DP_CTRL_STAT_R | (access->swd_overrun ? SWD_REQ_ORUNDETECT : 0U), STAGE_STICKY);
    access->confirmed_fault = (sticky & ~DP_KNOWN_TARGET_ERRORS) == 0U;
    access->ack = access->confirmed_fault ? DAP_ACK_FAULT : 0U;
    access->ctrl_stat = ctrl_stat;
    return false;
}

static bool batch_restore_csw(batch_access_t *access, uint32_t csw)
{
    uint32_t unused = 0U;
    access->restoring = true;
    if (access->diag)
        access->diag->restore_status = PROBER_STATUS_OK;
    return batch_write(access, AP_CSW_W, csw) && batch_complete_ap(access, &unused);
}

/* Only a confirmed abort allows another AP access. Use a separate receipt
 * so a failed cleanup cannot turn the original operation into a success. */
static probex_status_t batch_wait_restore(const batch_access_t *access, uint32_t csw)
{
    batch_access_t cleanup = *access;
    if (!batch_restore_csw(&cleanup, csw) || !batch_check_status(&cleanup))
        return cleanup.status;
    return access->status;
}

static probex_status_t batch_fault(batch_access_t *access, bool ignore_fault, bool restore_csw,
                                  uint32_t csw, arm_dap_batch_result_t *result)
{
    /* Preserve the failing wire response before any cleanup exchange. */
    if (!access->jtag)
        result->ack = access->ack;
    if (restore_csw && access->wait_aborted)
        return batch_wait_restore(access, csw);
    if (!ignore_fault || !access->confirmed_fault || (!access->jtag && !access->swd_timing_known))
        return access->status;

    /* Clear the observed target fault without replaying the failed access. A
     * CSW restore is safe once SELECT and the initial CSW read both completed. */
    result->ack = 0U;
    bool cleared;
    if (access->jtag) {
        uint32_t ctrl = access->ctrl_stat;
        if (ctrl == 0U && !batch_word(access, DP_CTRL_STAT_R, &ctrl))
            return access->status;
        const uint32_t sticky = ctrl & DP_STICKY_ERRORS;
        if (sticky & ~DP_KNOWN_TARGET_ERRORS)
            return PROBER_STATUS_IO_FAULT;
        cleared = sticky == 0U ||
            batch_write(access, DP_CTRL_STAT_W, ctrl & (DP_CTRL_SETTINGS | DP_STICKY_ERRORS));
    } else {
        cleared = batch_write(access, DP_ABORT_W, DP_ABORT_CLEAR_STICKY);
    }
    if (!cleared || (restore_csw && !batch_restore_csw(access, csw)) ||
        ((access->jtag || restore_csw) && !batch_check_status(access)))
        return access->status;
    result->ack = DAP_ACK_FAULT;
    result->continued = true;
    return PROBER_STATUS_IO_FAULT;
}

static probex_status_t prepare_tar_high(bool jtag, uint8_t ap, arm_dap_diag_t *diag);

#ifdef PROBEX_ARM_REGION_LIMIT
probex_status_t arm_dap_read_selected(bool jtag, uint8_t ap, uint8_t address, bool first,
                                       bool *overrun, uint32_t *value, uint8_t *ack)
{
    batch_access_t access = {.managed = true, .jtag = jtag, .swd_overrun = *overrun};
    /* A new USB command never inherits SELECT or CTRL/STAT from its
     * predecessor. Each AP access still has its own completion and fault. */
    if (first && (!batch_write(&access, DP_SELECT_W, ((uint32_t)ap << 24U) | (address & 0xf0U)) ||
                  !batch_read_swd_timing(&access))) {
        *ack = access.ack;
        return access.status;
    }
    *overrun = access.swd_overrun;
    if (batch_word(&access, 3U | (address & 12U), value) && batch_complete_ap(&access, value))
        batch_check_status(&access);
    *ack = access.ack;
    return access.status;
}
#endif

probex_status_t arm_dap_batch_register(bool jtag, uint8_t flags, uint8_t ap, uint8_t address,
                                      uint32_t *value, bool ignore_fault, arm_dap_batch_result_t *result)
{
    batch_access_t access = {.managed = true, .diag = result->diag, .jtag = jtag};
    const bool access_port = (flags & 1U) != 0U;
    if (jtag && access_port && arm_jtag_uses_protocol_v1())
        return PROBER_STATUS_UNAVAILABLE;
    const uint8_t request = flags | (address & 0x0cU);
    const bool accepted = (!access_port ||
        (batch_write(&access, DP_SELECT_W, ((uint32_t)ap << 24U) | (address & 0xf0U)) &&
         batch_read_swd_timing(&access))) &&
        batch_word(&access, request, value) &&
        (!access_port || (batch_complete_ap(&access, value) && batch_check_status(&access)));
    result->ack = access.ack;
    if (!accepted)
        return batch_fault(&access, ignore_fault, false, 0U, result);
    if ((flags & 2U) == 0U)
        *value = 0U;
    return PROBER_STATUS_OK;
}

#ifdef PROBEX_ARM_MEM_PIPELINE
static probex_status_t run_failure(arm_dap_mem_run_t *run, const batch_access_t *access)
{
    const bool restore = run->active && run->restore && access->wait_aborted;
    run->active = false;
    run->failed_ack = access->jtag ? 0U : access->ack;
    return restore ? batch_wait_restore(access, run->csw) : access->status;
}

probex_status_t arm_dap_mem_run_begin(arm_dap_mem_run_t *run, bool jtag, uint8_t ap)
{
    const probex_status_t status = prepare_tar_high(jtag, ap, run->diag);
    if (status != PROBER_STATUS_OK)
        return status;
    batch_access_t access = {.managed = true, .diag = run->diag, .jtag = jtag};
    if (!batch_write(&access, DP_SELECT_W, (uint32_t)ap << 24U) || !batch_read_swd_timing(&access) ||
        !batch_word(&access, AP_CSW_R, &run->csw) || !batch_complete_ap(&access, &run->csw) ||
        !batch_check_status(&access))
        return run_failure(run, &access);
    if (!(run->csw & 0x40U))
        return PROBER_STATUS_UNAVAILABLE;
    run->jtag = jtag;
    run->swd_overrun = access.swd_overrun;
    run->tar_valid = false;
    run->active = true;
    run->restore = (run->csw & 0x37U) != 2U;
    if (!run->restore)
        return PROBER_STATUS_OK;
    uint32_t selected = 0U;
    if (!batch_write(&access, AP_CSW_W, (run->csw & ~0x37U) | 2U) ||
        !batch_word(&access, AP_CSW_R, &selected) || !batch_complete_ap(&access, &selected) ||
        !batch_check_status(&access)) {
        return run_failure(run, &access);
    }
    return (selected & 0x77U) == 0x42U ? PROBER_STATUS_OK : PROBER_STATUS_UNAVAILABLE;
}

probex_status_t arm_dap_mem_run_word(arm_dap_mem_run_t *run, uint32_t address, bool read, uint32_t *value)
{
    if (run->jtag) {
        const probex_status_t status = arm_jtag_mem_scan(address, read, value);
        if (status != PROBER_STATUS_OK)
            run->active = false;
        return status;
    }

    /* CSW.AddrInc is disabled. Reuse TAR, never DRW data. Drain every
     * posted access and check sticky errors before advancing the index. */
    batch_access_t access = {.managed = true, .diag = run->diag, .swd_overrun = run->swd_overrun};
    const bool set_tar = !run->tar_valid || run->tar != address;
#ifdef PROBEX_SWD_MEM_WORD
    /* A boolean accelerator cannot supply per-transfer diagnostics. */
    if (!run->diag && !run->swd_overrun && PROBEX_SWD_MONITOR_ACTIVE()) {
        bool pending = false;
        const bool ok = PROBEX_SWD_MEM_WORD(address, set_tar, read, value, &pending);
        access.status = batch_safety();
        if (access.status == PROBER_STATUS_OK && !ok) {
            access.status = PROBEX_SWD_WINDOW_WAIT() ? PROBER_STATUS_BUSY : PROBER_STATUS_IO_FAULT;
            if (pending) {
                const probex_status_t abort = abort_pending_ap(0U, NULL);
                access.wait_aborted = abort == PROBER_STATUS_OK;
                if (!access.wait_aborted) access.status = abort;
            }
        }
        if (access.status != PROBER_STATUS_OK)
            return run_failure(run, &access);
    } else
#endif
    if ((set_tar && !batch_write(&access, AP_TAR_W, address)) ||
        !batch_word(&access, read ? AP_DRW_R : AP_DRW_W, value) ||
        !batch_complete_ap(&access, value) || !batch_check_status(&access)) {
        return run_failure(run, &access);
    }
    run->tar = address;
    run->tar_valid = true;
    if (!read)
        *value = 0U;
    return PROBER_STATUS_OK;
}

probex_status_t arm_dap_mem_run_end(arm_dap_mem_run_t *run)
{
    batch_access_t access = {.managed = true, .diag = run->diag, .jtag = run->jtag, .swd_overrun = run->swd_overrun};
    if (!run->active)
        return PROBER_STATUS_INVALID_STATE;
    run->active = false;
    if (!run->restore)
        return PROBER_STATUS_OK;
    if (!batch_restore_csw(&access, run->csw) || !batch_check_status(&access))
        return run_failure(run, &access);
    return PROBER_STATUS_OK;
}
#endif

probex_status_t arm_dap_batch_memory(bool jtag, uint8_t ap, unsigned width, uint32_t address,
                                    bool read, uint32_t *value, bool ignore_fault, arm_dap_batch_result_t *result)
{
    if (jtag && arm_jtag_uses_protocol_v1())
        return PROBER_STATUS_UNAVAILABLE;
    const probex_status_t preparation = prepare_tar_high(jtag, ap, result->diag);
    if (preparation != PROBER_STATUS_OK)
        return preparation;
    batch_access_t access = {.managed = true, .diag = result->diag, .jtag = jtag};
    uint32_t csw = 0U;
    if (!batch_write(&access, DP_SELECT_W, (uint32_t)ap << 24U) || !batch_read_swd_timing(&access) ||
        !batch_word(&access, AP_CSW_R, &csw) ||
        !batch_complete_ap(&access, &csw) || !batch_check_status(&access))
        return batch_fault(&access, ignore_fault, false, 0U, result);
    if (!(csw & 0x40U))
        return PROBER_STATUS_UNAVAILABLE;

    const uint32_t csw_mask = 0x37U;
    const unsigned size = width == 32U ? 2U : width == 16U ? 1U : 0U;
    const bool changed = (csw & csw_mask) != size;
    uint32_t selected_csw = csw;
    if (changed && (!batch_write(&access, AP_CSW_W, (csw & ~csw_mask) | size) ||
        !batch_word(&access, AP_CSW_R, &selected_csw) ||
        !batch_complete_ap(&access, &selected_csw) || !batch_check_status(&access)))
        return batch_fault(&access, ignore_fault, true, csw, result);
    const bool width_supported = (selected_csw & 0x40U) && (selected_csw & csw_mask) == size;

    const unsigned shift = (address & 3U) * 8U;
    uint32_t lane = *value << shift;
    if (width_supported &&
        (!batch_write(&access, AP_TAR_W, address) ||
         !batch_word(&access, read ? AP_DRW_R : AP_DRW_W, &lane) ||
         !batch_complete_ap(&access, &lane) || !batch_check_status(&access)))
        return batch_fault(&access, ignore_fault, changed, csw, result);

    /* Restore CSW and drain the posted write before reading CTRL/STAT. */
    if (changed && (!batch_restore_csw(&access, csw) || !batch_check_status(&access))) {
        if (!jtag)
            result->ack = access.ack;
        return access.status; /* A teardown failure is never an ignorable data fault. */
    }
    if (!width_supported)
        return PROBER_STATUS_UNAVAILABLE;
    *value = read ? (lane >> shift) & (UINT32_MAX >> (32U - width)) : 0U;
    return PROBER_STATUS_OK;
}

static bool batch_dp_version(batch_access_t *access, bool adiv6)
{
    if (access->jtag && arm_jtag_uses_protocol_v1() != adiv6) {
        access->status = PROBER_STATUS_UNAVAILABLE;
        return false;
    }
    if (access->jtag && !adiv6)
        return true; /* Some legacy JTAG DPs have only an IDCODE. */

    uint32_t dpidr = 0U;
    if (!batch_write(access, DP_SELECT_W, 0U) || !batch_word(access, DP_DPIDR_R, &dpidr))
        return false;
    const unsigned version = (dpidr >> 12U) & 15U;
    if (!(dpidr & 1U) || (adiv6 ? version != 3U : version == 0U || version >= 3U)) {
        access->status = PROBER_STATUS_UNAVAILABLE;
        access->ack = 0U;
        return false;
    }
    return true;
}

probex_status_t arm_dap_prepare_legacy_tar_high(bool jtag, uint8_t ap)
{
    return prepare_tar_high(jtag, ap, NULL);
}

static probex_status_t prepare_tar_high(bool jtag, uint8_t ap, arm_dap_diag_t *diag)
{
    if (!arm_dap_tar_high_needs_clear(ap))
        return PROBER_STATUS_OK;
    batch_access_t access = {.diag = diag, .jtag = jtag};
    const uint32_t select = (uint32_t)ap << 24U;
    uint32_t cfg = 0U;
    uint32_t unused = 0U;
    /* A CSW access terminates an incomplete large-data sequence before
     * touching CFG or TAR. The AP remains selected throughout verification. */
    if (!batch_dp_version(&access, false) || !batch_write(&access, DP_SELECT_W, select) ||
        !batch_read_swd_timing(&access) || !batch_word(&access, AP_CSW_R, &unused) ||
        !batch_complete_ap(&access, &unused) || !batch_check_status(&access) ||
        !batch_write(&access, DP_SELECT_W, select | 0xf0U) ||
        !batch_word(&access, AP_CFG_R, &cfg) || !batch_complete_ap(&access, &cfg) ||
        !batch_write(&access, DP_SELECT_W, select))
        return access.status;
    if (cfg & AP_CFG_LONG_ADDRESS) {
        if (!batch_write(&access, AP_TAR_HIGH_W, 0U) || !batch_complete_ap(&access, &unused) ||
            !batch_word(&access, AP_TAR_HIGH_R, &unused) || !batch_complete_ap(&access, &unused))
            return access.status;
        if (unused != 0U)
            return PROBER_STATUS_IO_FAULT;
    }
    return batch_check_status(&access) ? PROBER_STATUS_OK : access.status;
}

static bool batch_apv2_select(batch_access_t *access, uint64_t address, arm_dap_apv2_cache_t *cache)
{
    const uint64_t bank = address & ~UINT64_C(15);
    const bool valid = cache && cache->asize;
    unsigned asize;
    if (valid) {
        asize = cache->asize;
        if (cache->bank == bank) {
            /* A fresh receipt still needs the bank for wire-stage decoding. */
            access->bank = (uint8_t)bank;
            return true;
        }
    } else {
        uint32_t dpidr1 = 0U;
        if (!batch_dp_version(access, true) ||
            !batch_write(access, DP_SELECT_W, 1U) || !batch_word(access, DP_DPIDR_R, &dpidr1))
            return false;
        asize = dpidr1 & 0x7fU;
    }
    const bool valid_size = asize == 12U || asize == 20U || asize == 32U ||
        asize == 40U || asize == 48U || asize == 52U;
    if (!valid_size || (address >> asize) != 0U) {
        if (!batch_write(access, DP_SELECT_W, 0U))
            return false;
        access->status = PROBER_STATUS_UNAVAILABLE;
        access->ack = 0U;
        return false;
    }
    if (asize > 32U && (!valid || (cache->bank >> 32U) != (bank >> 32U)) &&
        (!batch_write(access, DP_SELECT_W, 5U) ||
         !batch_write(access, DP_CTRL_STAT_W, (uint32_t)(address >> 32U))))
        return false;
    if (!batch_write(access, DP_SELECT_W, (uint32_t)bank)) return false;
    if (cache) {
        cache->asize = asize;
        cache->bank = bank;
    }
    return true;
}

probex_status_t arm_dap_batch_apv2(bool jtag, bool read, uint64_t address, uint32_t *value, arm_dap_batch_result_t *result)
{
    return arm_dap_batch_apv2_cached(jtag, read, address, value, result, NULL);
}

probex_status_t arm_dap_batch_apv2_cached(bool jtag, bool read, uint64_t address, uint32_t *value, arm_dap_batch_result_t *result,
                                         arm_dap_apv2_cache_t *cache)
{
    batch_access_t access = {.diag = result->diag, .jtag = jtag};
    access.generic_ap = (address & 0xf00U) != 0xd00U;
    const uint8_t request = (read ? 3U : 1U) | (address & 0x0cU);
    const bool success = batch_apv2_select(&access, address, cache) && batch_read_swd_timing(&access) &&
        batch_word(&access, request, value) &&
        batch_complete_ap(&access, value) && batch_check_status(&access);
    result->ack = access.ack;
    if (cache && (!success || !read)) cache->asize = 0;
    if (!success)
        return access.status;
    if (!read)
        *value = 0U;
    return PROBER_STATUS_OK;
}

static bool batch_extended_mem_select(batch_access_t *access, const arm_dap_extended_mem_t *request,
                                      uint32_t *control_select)
{
    if (request->architecture == 6U) {
        *control_select = (uint32_t)request->ap | 0xd00U;
        return batch_apv2_select(access, request->ap | 0xdf0U, NULL);
    }
    *control_select = (uint32_t)request->ap << 24U;
    return batch_dp_version(access, false) && batch_write(access, DP_SELECT_W, *control_select | 0xf0U);
}

static bool batch_mem_data(batch_access_t *access, uint32_t words[2], bool wide, bool read)
{
    const uint8_t request = read ? AP_DRW_R : AP_DRW_W;
    if (!batch_word(access, request, &words[0]))
        return false;
    if (!wide)
        return batch_complete_ap(access, &words[0]);

    /* Keep the two DRW accesses adjacent in AP space. The second posted SWD
     * read captures the first word. RDBUFF then completes the second word. */
    if (read && !access->jtag)
        return batch_word(access, request, &words[0]) && batch_complete_ap(access, &words[1]);
    return batch_word(access, request, &words[1]) && batch_complete_ap(access, &words[1]);
}

/* Only the owner may touch SELECT/CSW between open and close. Keep
 * CSW protection attributes from the target or its DFP security view. */
static inline bool swd_checks_each_window(void)
{
#ifdef PROBEX_ARM_APV2_BLOCK
    return true;
#else
    return false;
#endif
}

static probex_status_t configure_apv2(arm_dap_apv2_window_t *window, bool jtag, uint64_t base,
                                   bool increment, bool require_long)
{
    *window = (arm_dap_apv2_window_t){.jtag = jtag};
    if ((base & 0xfffU) || (base >> 52U))
        return PROBER_STATUS_INVALID_ARGUMENT;
    batch_access_t access = {.jtag = jtag};
    uint32_t id = 0U, cfg = 0U;
    if (!batch_apv2_select(&access, base | 0xdf0U, NULL) || !batch_read_swd_timing(&access) ||
        !batch_word(&access, AP_IDR_R, &id) || !batch_complete_ap(&access, &id) ||
        !batch_word(&access, AP_CFG_R, &cfg) || !batch_complete_ap(&access, &cfg) ||
        !batch_check_status(&access))
        return access.status;
    if (((id >> 13U) & 15U) != 8U || (id & 0x1f00U) || (cfg & 1U))
        return PROBER_STATUS_UNAVAILABLE;

    window->long_address = (cfg & AP_CFG_LONG_ADDRESS) != 0U;
    if (require_long && !window->long_address)
        return PROBER_STATUS_UNAVAILABLE;
    window->overrun = access.swd_overrun;
    uint32_t csw = 0U;
    if (!batch_write(&access, DP_SELECT_W, (uint32_t)base | 0xd00U) ||
        !batch_word(&access, AP_CSW_R, &csw) || !batch_complete_ap(&access, &csw) ||
        !batch_check_status(&access))
        return access.status;
    if (!(csw & 0x40U))
        return PROBER_STATUS_UNAVAILABLE;
    window->saved_csw = csw;
    const uint32_t mode = increment ? 0x12U : 2U;
    const uint32_t mask = 0xf37U;
    if ((csw & mask) != mode) {
        if (!batch_write(&access, AP_CSW_W, (csw & ~mask) | mode) ||
            !batch_word(&access, AP_CSW_R, &csw) || !batch_complete_ap(&access, &csw) ||
            !batch_check_status(&access)) {
            if (access.wait_aborted)
                return batch_wait_restore(&access, window->saved_csw);
            return access.status;
        }
        window->restore = true;
        if (!(csw & 0x40U) || (csw & mask) != mode)
            return PROBER_STATUS_UNAVAILABLE;
    }
    /* The block path writes and verifies TAR_HIGH before its first window. */
    /* Retain the single TAR_HIGH clear for ordinary 32-bit SWD. Only
     * JTAG, wide addresses and the pipelined port require readback. */
    if (increment && (jtag || require_long || swd_checks_each_window()))
        return PROBER_STATUS_OK;
    if ((cfg & AP_CFG_LONG_ADDRESS) && !batch_write(&access, AP_TAR_HIGH_W, 0U)) {
        const bool restore = window->restore && access.wait_aborted;
        window->restore = false;
        return restore ? batch_wait_restore(&access, window->saved_csw) : access.status;
    }
    return PROBER_STATUS_OK;
}

/* Preserve wire completion independently of the command result. A verified
 * but unsuitable AP, CSW or address width returns UNAVAILABLE after a
 * completed access. A failed exchange must never authorize more clocks. */
static probex_status_t apv2_open(arm_dap_apv2_window_t *window, bool jtag, uint64_t base,
                                bool increment, bool require_long)
{
    const probex_status_t status = configure_apv2(window, jtag, base, increment, require_long);
    window->failed = status != PROBER_STATUS_OK && status != PROBER_STATUS_UNAVAILABLE;
    return status;
}

probex_status_t arm_dap_apv2_open(arm_dap_apv2_window_t *window, bool jtag, uint64_t base)
{
    return apv2_open(window, jtag, base, false, false);
}

probex_status_t arm_dap_apv2_word(arm_dap_apv2_window_t *window, uint32_t address,
                                  uint32_t *value, bool write)
{
    batch_access_t access = {.jtag = window->jtag, .swd_overrun = window->overrun};
    if (window->failed)
        return PROBER_STATUS_INVALID_STATE;
    uint32_t data = write ? *value : 0U;
    if (!batch_write(&access, AP_TAR_W, address) ||
        !batch_word(&access, write ? AP_DRW_W : AP_DRW_R, &data) ||
        !batch_complete_ap(&access, &data) || !batch_check_status(&access)) {
        /* Do not let core-register cleanup issue more AP writes after a
         * failed transfer. SELECT or a posted completion may be uncertain. */
        window->failed = true;
        const bool restore = window->restore && access.wait_aborted;
        window->restore = false;
        return restore ? batch_wait_restore(&access, window->saved_csw) : access.status;
    }
    if (!write)
        *value = data;
    return PROBER_STATUS_OK;
}

probex_status_t arm_dap_apv2_close(arm_dap_apv2_window_t *window)
{
    if (!window->jtag && g_arm_swd_error.sampled) {
        window->restore = false;
        return PROBER_STATUS_IO_FAULT;
    }
    if (!window->restore)
        return PROBER_STATUS_OK;
    batch_access_t access = {.jtag = window->jtag, .swd_overrun = window->overrun};
    window->restore = false;
    if (!batch_restore_csw(&access, window->saved_csw) || !batch_check_status(&access))
        return access.status;
    return PROBER_STATUS_OK;
}

probex_status_t arm_dap_batch_extended_mem(bool jtag, const arm_dap_extended_mem_t *request,
                                           uint64_t *value, arm_dap_batch_result_t *result)
{
    batch_access_t access = {.diag = result->diag, .jtag = jtag};
    result->ack = 0U;
    bool restore_on_wait = false;
    uint32_t saved_csw = 0U;
    uint32_t control_select;
    uint32_t ap_id = 0U;
    uint32_t cfg = 0U;
    if (!batch_extended_mem_select(&access, request, &control_select) || !batch_read_swd_timing(&access) ||
        !batch_word(&access, AP_IDR_R, &ap_id) || !batch_complete_ap(&access, &ap_id) ||
        !batch_word(&access, AP_CFG_R, &cfg) || !batch_complete_ap(&access, &cfg) ||
        !batch_check_status(&access))
        goto failed;
    const bool wide = request->width == 64U;
    const bool long_address = (cfg & AP_CFG_LONG_ADDRESS) != 0U;
    const uint32_t upper = (uint32_t)(request->address >> 32U);
    if (((ap_id >> 13U) & 15U) != 8U || (ap_id & 0x1f00U) || (cfg & 1U) ||
        (wide && !(cfg & AP_CFG_LARGE_DATA)) || (upper && !long_address))
        return PROBER_STATUS_UNAVAILABLE;

    uint32_t selected_csw = 0U;
    const unsigned size = wide ? 3U : request->width == 32U ? 2U : request->width == 16U ? 1U : 0U;
    const uint32_t csw_mask = 0xf37U;
    if (!batch_write(&access, DP_SELECT_W, control_select) ||
        !batch_word(&access, AP_CSW_R, &saved_csw) || !batch_complete_ap(&access, &saved_csw) ||
        !batch_check_status(&access))
        goto failed;
    if (!(saved_csw & 0x40U))
        return PROBER_STATUS_UNAVAILABLE;
    const bool changed = (saved_csw & csw_mask) != size;
    selected_csw = saved_csw;
    restore_on_wait = changed;
    if (changed && (!batch_write(&access, AP_CSW_W, (saved_csw & ~csw_mask) | size) ||
        !batch_word(&access, AP_CSW_R, &selected_csw) || !batch_complete_ap(&access, &selected_csw) ||
        !batch_check_status(&access)))
        goto failed;

    const bool width_supported = (selected_csw & 0x40U) && (selected_csw & csw_mask) == size;
    const bool may_leave_high_tar = width_supported && long_address && request->architecture == 5U;
    const bool read = request->read;
    const unsigned shift = (request->address & 3U) * 8U;
    uint32_t words[2] = {(uint32_t)*value << shift, (uint32_t)(*value >> 32U)};
    if (width_supported) {
        /* Clear TAR high to keep established 32-bit ADIv5 APIs usable. */
        if ((long_address && !batch_write(&access, AP_TAR_HIGH_W, upper)) ||
            !batch_write(&access, AP_TAR_W, (uint32_t)request->address) ||
            !batch_mem_data(&access, words, wide, read) || !batch_check_status(&access) ||
            (upper && !batch_write(&access, AP_TAR_HIGH_W, 0U))) {
            if (may_leave_high_tar)
                mark_tar_high_dirty((uint8_t)request->ap);
            goto failed;
        }
    }
    restore_on_wait = false; /* Do not repeat a failed teardown write. */
    /* A trailing TAR high write also needs a drain when CSW was unchanged. */
    uint32_t unused = 0U;
    if ((changed && !batch_restore_csw(&access, saved_csw)) ||
        (!changed && upper && !batch_complete_ap(&access, &unused)) ||
        ((changed || upper) && !batch_check_status(&access))) {
        if (may_leave_high_tar)
            mark_tar_high_dirty((uint8_t)request->ap);
        goto failed;
    }
    if (!width_supported)
        return PROBER_STATUS_UNAVAILABLE;
    *value = read ? (((uint64_t)words[1] << 32U) | (words[0] >> shift)) &
        (UINT64_MAX >> (64U - request->width)) : 0U;
    return PROBER_STATUS_OK;

failed:
    /* Preserve the failing transfer's ACK, never a previous successful
     * word or a synthetic OK on an unsupported configuration. */
    result->ack = access.ack;
    if (restore_on_wait && access.wait_aborted)
        return batch_wait_restore(&access, saved_csw);
    return access.status;
}

static bool target_select_phase(batch_access_t *access, unsigned bits, bool drive, uint64_t data)
{
    access->status = batch_safety();
    if (access->status != PROBER_STATUS_OK)
        return false;
    const bool sent = probex_swd_sequence(bits, drive, data, NULL);
    access->status = batch_safety();
    if (access->status != PROBER_STATUS_OK)
        return false;
    access->status = sent ? PROBER_STATUS_OK : PROBER_STATUS_IO_FAULT;
    return sent;
}

static bool wake_multidrop_swd(batch_access_t *access)
{
    /* Put either active protocol into Dormant, then send the SWD alert. */
    return target_select_phase(access, 56U, true, UINT64_MAX) &&
        target_select_phase(access, 16U, true, 0xe3bcU) &&
        target_select_phase(access, 56U, true, UINT64_MAX) &&
        target_select_phase(access, 31U, true, 0x33bbbbbaU) &&
        target_select_phase(access, 8U, true, 0xffU) &&
        target_select_phase(access, 64U, true, UINT64_C(0x86852d956209f392)) &&
        target_select_phase(access, 64U, true, UINT64_C(0x19bc0ea2e3ddafe9)) &&
        target_select_phase(access, 12U, true, 0x1a0U);
}

probex_status_t arm_dap_batch_select_target(uint32_t targetsel, bool wake, uint64_t *identity, uint8_t *ack)
{
    batch_access_t access = {0};
    *ack = 0U;
    const uint64_t data = targetsel | ((uint64_t)__builtin_parity(targetsel) << 32U);
    if ((wake && !wake_multidrop_swd(&access)) ||
        !target_select_phase(&access, 56U, true, UINT64_MAX) ||
        !target_select_phase(&access, 2U, true, 0U) ||
        !target_select_phase(&access, 8U, true, 0x99U) ||
        !target_select_phase(&access, 5U, false, 0U) ||
        !target_select_phase(&access, 35U, true, data))
        return access.status;

    uint32_t dpidr = 0U;
    if (!batch_word(&access, DP_DPIDR_R, &dpidr)) {
        *ack = access.ack;
        return access.status;
    }
    const unsigned version = (dpidr >> 12U) & 15U;
    if (!(dpidr & 1U) || (version != 2U && version != 3U))
        return PROBER_STATUS_IO_FAULT;

    uint32_t targetid = 0U;
    uint32_t dlpidr = 0U;
    /* Bank 2 and 3 offset 0x4 contain TARGETID and DLPIDR respectively. */
    if (!batch_write(&access, DP_SELECT_W, 2U) ||
        !batch_word(&access, DP_CTRL_STAT_R, &targetid) ||
        !batch_write(&access, DP_SELECT_W, 3U) ||
        !batch_word(&access, DP_CTRL_STAT_R, &dlpidr) ||
        !batch_write(&access, DP_SELECT_W, 0U)) {
        *ack = access.ack;
        return access.status;
    }
    const uint32_t selected = (targetid & 0x0fffffffU) | (dlpidr & 0xf0000000U);
    if (selected != targetsel || (dlpidr & 15U) != 1U)
        return PROBER_STATUS_IO_FAULT;
    *ack = DAP_ACK_OK;
    *identity = ((uint64_t)selected << 32U) | dpidr;
    return PROBER_STATUS_OK;
}

/* A block has no per-word receipt. Only a complete WAIT and an
 * acknowledged ABORT on the same live link permit a borrowed CSW write. */
static void abort_block_wait(bool *aborted)
{
    uint32_t abort = DP_ABORT_DAPABORT | DP_ABORT_CLEAR_STICKY;
    uint8_t ack = 0U;
    if (!probex_usb_protocol_reset_pending() && probex_board_voltage_matched_for_debug() &&
        probex_swd_exchange(DP_ABORT_W, &abort, &ack, NULL) && ack == DAP_ACK_OK && aborted)
        *aborted = true;
}

#ifdef PROBEX_DAP_ILM_TAIL
DAP_RESIDENT(dap_word_checked)
#endif
static bool dap_word_checked(uint8_t request, uint32_t *value, bool *aborted)
{
    uint8_t ack = 0U;
    if (probex_usb_protocol_reset_pending() || !probex_swd_exchange(request, value, &ack, NULL))
        return false;
    if (ack == DAP_ACK_WAIT && pending_ap_request(request))
        abort_block_wait(aborted);
    return ack == DAP_ACK_OK;
}

static bool dap_word(uint8_t request, uint32_t *value)
{
    return dap_word_checked(request, value, NULL);
}

static bool dap_write(uint8_t request, uint32_t value)
{
    return dap_word(request, &value);
}

static bool dap_sequences_ready(void)
{
    return probex_swd_mem_sequence && probex_swd_mem_sequence_ready && probex_swd_mem_sequence_ready();
}

static bool dap_read_pair(uint8_t first, uint8_t last, uint32_t *result)
{
    if (!dap_sequences_ready())
        return dap_word(first, result) && dap_word(last, result);
    uint32_t discarded;
    return !probex_usb_protocol_reset_pending() && probex_swd_mem_sequence(first, last, &discarded, result);
}

/* A fixed sampling scope temporarily borrows CSW. Ordinary incrementing
 * memory batches own their configuration until the next selection. */
static struct {
    uint32_t hz;
    uint32_t saved_csw;
    uint8_t ap;
    bool open, window, write, restore, sampling;
} s_swd;

static bool finish_swd_write(void)
{
    uint32_t status;
    return dap_word(DP_RDBUFF_R, &status) && dap_word(DP_CTRL_STAT_R, &status) &&
           !(status & DP_STICKY_ERRORS);
}

static bool mem_ap_configure(uint8_t ap, bool increment)
{
    uint32_t csw;
    const uint32_t select = (uint32_t)ap << 24U;
    if (probex_swd_transaction && dap_sequences_ready()) {
        probex_swd_result_t result;
        if (probex_usb_protocol_reset_pending() ||
            !probex_swd_transaction(PROBEX_SWD_SELECT_CSW, select, 1U, NULL, &result))
            return false;
        csw = result.data[0];
    } else if (!dap_write(DP_SELECT_W, select) || !dap_read_pair(AP_CSW_R, DP_RDBUFF_R, &csw)) {
        return false;
    }
#ifdef PROBEX_AP_READY_WAIT_US
    /* Allow DeviceEn to settle on return from JTAG. A fault, sticky
     * status, or cancellation still terminates the request immediately. */
    if (!(csw & 0x40U)) {
        uint32_t start = probex_pal_cycles32_now();
        uint32_t limit = (probex_pal_cycles_hz() / 1000000U) * PROBEX_AP_READY_WAIT_US;
        do {
            uint32_t status;
            if (probex_usb_protocol_reset_pending() || !dap_word(DP_CTRL_STAT_R, &status) ||
                (status & DP_STICKY_ERRORS) || probex_pal_cycles32_now() - start >= limit)
                return false;
            probex_pal_delay_us(250U);
            if (!dap_read_pair(AP_CSW_R, DP_RDBUFF_R, &csw))
                return false;
        } while (!(csw & 0x40U));
    }
#endif
    if (!(csw & 0x40U) || probex_usb_protocol_reset_pending())
        return false;
    /* Keep the AP's protection attributes and select 32-bit accesses. */
    const uint32_t desired = (csw & ~0x37U) | (increment ? 0x12U : 0x02U);
    if (!increment) {
        s_swd.sampling = true;
        s_swd.saved_csw = csw;
        s_swd.restore = desired != csw;
    }
    /* Compare the freshly drained CSW, never a value cached across sessions. */
    return desired == csw || dap_write(AP_CSW_W, desired);
}

#ifdef PROBEX_ENABLE_ARM_STRICT_DUMP
PROBER_DEBUG_RAMFUNC
#endif
static bool dap_burst(unsigned words, const uint8_t *write_data, uint8_t *read_data, bool *aborted)
{
    const bool lock = !probex_board_info()->swd_burst_irq_safe;
    const uint32_t irq = lock ? probex_pal_irq_lock() : 0U;
    bool wait = false;
    const bool success = !probex_usb_protocol_reset_pending() &&
        probex_swd_mem_ap_burst(words, write_data, read_data, &wait);
    if (!success && wait)
        abort_block_wait(aborted);
    if (lock)
        probex_pal_irq_unlock(irq);
    return success;
}

static inline unsigned mem_ap_burst_words(uint32_t hz)
{
    if (probex_board_info()->arm_mem_burst_all_rates) {
        return MEM_AP_TAR_WINDOW_BYTES / 4U;
    }
    /* Keep slow transfers on sliced wire phases. At faster clocks this
     * limit bounds the time between IRQ and link-health service points. */
    return hz < 1000000U ? 0U : MIN(MEM_AP_BURST_WORDS, hz / 625000U);
}

#ifdef PROBEX_DAP_ILM_TAIL
DAP_RESIDENT(mem_ap_read_words)
#endif
static bool mem_ap_read_words(uint32_t address, unsigned words, uint8_t *data, unsigned burst_words,
                              bool rtt, bool *aborted)
{
    if ((rtt || probex_board_info()->arm_mem_burst_all_rates) && probex_swd_rtt_read_burst != NULL && words != 0U) {
        return probex_swd_rtt_read_burst(address, words, data);
    }
    if (!dap_word_checked(AP_TAR_W, &address, aborted))
        return false;
    uint32_t value;
    /* Prime the posted AP read using the same path as the following DRWs. */
    const bool primed = burst_words ? dap_burst(1U, NULL, (uint8_t *)&value, aborted)
                                   : dap_word_checked(AP_DRW_R, &value, aborted);
    if (!primed)
        return false;
    unsigned i = 0U;
    if (burst_words) {
        uint32_t staged[MEM_AP_BURST_WORDS];
        const bool aligned = ((uintptr_t)data & 1U) == 0U;
        for (; i + 1U < words;) {
            unsigned count = MIN(words - i - 1U, aligned ? burst_words : MIN(burst_words, MEM_AP_BURST_WORDS));
            uint8_t *destination = data + i * 4U;
            if (!dap_burst(count, NULL, aligned ? destination : (uint8_t *)staged, aborted))
                return false;
            if (!aligned)
                probex_memcpy(destination, staged, count * sizeof(uint32_t));
            i += count;
        }
    }
    for (; i < words; ++i) {
        const bool last = i + 1U == words;
        if (!dap_word_checked(last ? DP_RDBUFF_R : AP_DRW_R, &value, aborted))
            return false;
        probex_store_le32(data + i * 4U, value);
    }
    return true;
}

DAP_RESIDENT(mem_ap_write_words)
static bool mem_ap_write_words(unsigned words, const uint8_t *data, unsigned burst_words, bool *aborted)
{
    /* The all-rate backend stages even unaligned USB data in its own DMA
     * records before starting the wire. Keep a whole TAR window together. */
    if (!probex_board_info()->arm_mem_burst_all_rates && words < 16U)
        burst_words = 0U;
    if (burst_words && probex_board_info()->arm_mem_burst_all_rates && words <= burst_words) {
        return dap_burst(words, data, NULL, aborted);
    }
    unsigned i = 0U;
    if (burst_words) {
        uint32_t staged[MEM_AP_BURST_WORDS];
        const bool aligned = ((uintptr_t)data & 3U) == 0U;
        for (; i < words;) {
            unsigned count = MIN(words - i, aligned ? burst_words : MIN(burst_words, MEM_AP_BURST_WORDS));
            const uint8_t *source = data + i * 4U;
            /* Stage unaligned USB payloads before the clock's IRQ guard. */
            if (!aligned) {
                probex_memcpy(staged, source, count * sizeof(uint32_t));
                source = (const uint8_t *)staged;
            }
            if (!dap_burst(count, source, NULL, aborted))
                return false;
            i += count;
        }
    }
    for (; i < words; ++i) {
        uint32_t value = probex_load_le32(data + i * 4U);
        if (!dap_word_checked(AP_DRW_W, &value, aborted))
            return false;
    }
    return true;
}


bool arm_dap_read_batch_matches(uint32_t hz, uint8_t ap)
{
    return s_swd.open && !s_swd.sampling && !s_swd.window && !s_swd.write && s_swd.hz == hz && s_swd.ap == ap;
}

/* Arm Debug Interface Architecture Specification, B4.1.1 Basic operation:
 *
 * ADIv5.0 to ADIv5.2, ARM IHI 0031G, p. B4-106
 * https://documentation-service.arm.com/static/622222b2e6f58973271ebc21?token=#page=106
 * "continue to clock the SWD interface with at least 8 idle cycles."
 *
 * ADIv6.0, ARM IHI 0074D, p. B4-114
 * https://documentation-service.arm.com/static/62221ef4e6f58973271ebc1d#page=114
 * "continue to clock the SWD interface with at least eight idle cycles."
 *
 * B4.1.4 defines idle as SWDIO low. A new request may start immediately.
 * Pay the remaining clocks once at the end of a drained batch, never per
 * word. Parking holds SWCLK low after the last edge and cannot replace it.
 */
enum { SWD_STOP_IDLE_CYCLES = 8U };

typedef enum {
    SWD_ABORT,    /* Unknown wire ownership. Do not drive SWDIO. */
    SWD_RELEASE,  /* Completed transfer. Return the pins to the board. */
    SWD_PARK      /* Completed transfer. The board may keep SWCLK low. */
} swd_end_mode_t;

static void end_swd(swd_end_mode_t mode)
{
    const probex_board_info_t *board = probex_board_info();
    const unsigned sent = board->swd_packet_idle_cycles;

    /* Slow clocks must run outside the IRQ lock. If the link is no longer
     * safe, release immediately and never leave the pins parked. */
    if (mode != SWD_ABORT && sent < SWD_STOP_IDLE_CYCLES) {
        const unsigned remaining = SWD_STOP_IDLE_CYCLES - sent;
        if (batch_safety() != PROBER_STATUS_OK ||
            !probex_swd_sequence(remaining, true, 0U, NULL))
            mode = SWD_ABORT;
    }

    const uint32_t irq = probex_pal_irq_lock();
    if (mode == SWD_PARK && board->finish_swd_memory && batch_safety() == PROBER_STATUS_OK)
        board->finish_swd_memory();
    else
        probex_swd_stop();

    s_swd.window = false;
    s_swd.sampling = false;
    s_swd.restore = false;
    s_swd.open = false;
    probex_pal_irq_unlock(irq);
}

#ifdef PROBEX_CJTAG_FRAME_SCAN
PROBER_DEBUG_RAMFUNC
#endif
void arm_dap_close_batch(void)
{
    if (s_swd.open)
        end_swd(SWD_ABORT);
}

void arm_dap_release_batch(void)
{
    /* Only a retained, drained memory batch may be released here.
     * Posted sample streams own their own flush and CSW restoration. */
    if (s_swd.open)
        end_swd(s_swd.window || s_swd.sampling ? SWD_ABORT : SWD_RELEASE);
}

void arm_dap_finish_batch(void)
{
    if (s_swd.open)
        end_swd(SWD_PARK);
}

void arm_dap_release_packet(void)
{
    end_swd(SWD_RELEASE);
}

void arm_dap_end_swd(bool drained)
{
    /* Raw SWJ callers own the exact bit count. */
    end_swd(drained ? SWD_PARK : SWD_ABORT);
}

/* ADIv5 IHI 0031G and ADIv6 IHI 0074D B4.1.1, quoted at end_swd.
 * A register timeout or an invalid RTT descriptor says nothing about the
 * final wire response. CSW restoration can itself be the last packet. */
probex_status_t arm_dap_finish_apv2(arm_dap_apv2_window_t *window)
{
    const probex_status_t restore = arm_dap_apv2_close(window);
    if (!window->jtag)
        arm_dap_end_swd(restore == PROBER_STATUS_OK && !window->failed);
    return restore;
}

static probex_status_t swd_fault(void)
{
    return probex_usb_protocol_reset_pending() ? PROBER_STATUS_CANCELLED : PROBER_STATUS_IO_FAULT;
}

static probex_status_t open_swd_ap(uint32_t hz, uint8_t ap, bool write, bool increment)
{
    if (!probex_board_swd_prepare_clock(hz))
        return PROBER_STATUS_UNAVAILABLE;
    s_swd.open = !probex_usb_protocol_reset_pending() && probex_swd_start(hz);
    if (!s_swd.open)
        return probex_usb_protocol_reset_pending() ? PROBER_STATUS_CANCELLED : PROBER_STATUS_UNAVAILABLE;
    s_swd.ap = ap;
    s_swd.hz = hz;
    s_swd.write = write;
    const probex_status_t preparation = arm_dap_prepare_legacy_tar_high(false, ap);
    if (preparation != PROBER_STATUS_OK) {
        arm_dap_close_batch();
        return preparation;
    }
    if (!mem_ap_configure(ap, increment)) {
        arm_dap_close_batch();
        return swd_fault();
    }
    return PROBER_STATUS_OK;
}

probex_status_t arm_dap_window_begin(uint32_t hz, uint8_t ap, uint32_t base)
{
    if (arm_jtag_selected() || !arm_dap_read_batch_matches(hz, ap) ||
        (!probex_board_info()->arm_core_banked_reads && !dap_sequences_ready()))
        return PROBER_STATUS_UNAVAILABLE;
    if (base & 15U)
        return PROBER_STATUS_INVALID_ARGUMENT;
    /* BD0..3 address TAR[31:4] directly and never advance TAR. */
    if (!dap_write(AP_TAR_W, base) || !finish_swd_write() ||
        !dap_write(DP_SELECT_W, ((uint32_t)ap << 24U) | 0x10U)) {
        arm_dap_close_batch();
        return swd_fault();
    }
    s_swd.window = true;
    return PROBER_STATUS_OK;
}

#ifdef PROBEX_SWD_WINDOW_30
static bool window_word(uint8_t request, uint32_t *value)
{
    bool wait = false;
    const bool ok = probex_swd_window_word(request, value, &wait);
    if (!ok && wait && pending_ap_request(request))
        abort_block_wait(NULL);
    return ok;
}
#endif

probex_status_t arm_dap_window_read(unsigned offset, uint32_t *value, const uint8_t *selector)
{
    if (!s_swd.window)
        return PROBER_STATUS_INVALID_STATE;
    if (!value || offset > 12U || (offset & 3U) || (selector && offset != 0U))
        return PROBER_STATUS_INVALID_ARGUMENT;
    if (!s_swd.open || probex_usb_protocol_reset_pending())
        return swd_fault();

    /* BD1 writes DCRSR (REGWnR clear). The following ordered BD0
     * read drains the write before its own RDBUFF and CTRL/STAT.
     * A WAIT on BD0 must never repeat the selector write. */
    uint32_t status = 0U, result = 0U;
#ifdef PROBEX_SWD_WINDOW_30
    if (s_swd.hz == 30000000U) {
        uint32_t scratch = selector ? *selector : 0U;
        if ((selector && !window_word(AP_BD1_W, &scratch)) ||
            !window_word((uint8_t)(offset | 3U), &scratch) ||
            !window_word(DP_RDBUFF_R, &result) ||
            !window_word(DP_CTRL_STAT_R, &status))
            return swd_fault();
    } else
#endif
    if (!dap_sequences_ready()) {
        if (!probex_board_info()->arm_core_banked_reads)
            return swd_fault();
        /* Scalar SWD has the same posted-read ordering as the fused sequence. */
        uint32_t discarded = 0U;
        if ((selector && !dap_write(AP_BD1_W, *selector)) ||
            !dap_word((uint8_t)(offset | 3U), &discarded) ||
            !dap_word(DP_RDBUFF_R, &result) || !dap_word(DP_CTRL_STAT_R, &status))
            return swd_fault();
    } else if (selector && probex_swd_transaction) {
        probex_swd_result_t poll;
        if (!probex_swd_transaction(PROBEX_SWD_REG_POLL, *selector, 1U, NULL, &poll))
            return swd_fault();
        result = poll.data[0];
        status = poll.status;
    } else if ((selector && !dap_write(AP_BD1_W, *selector)) || probex_usb_protocol_reset_pending() ||
               !probex_swd_mem_sequence((uint8_t)(offset | 3U), DP_CTRL_STAT_R, &result, &status)) {
        return swd_fault();
    }
    if ((status & DP_STICKY_ERRORS) || probex_usb_protocol_reset_pending())
        return swd_fault();
    *value = result;
    return PROBER_STATUS_OK;
}

probex_status_t arm_dap_window_end(void)
{
    if (!s_swd.window)
        return PROBER_STATUS_INVALID_STATE;
    s_swd.window = false;
    if (!s_swd.open || (!probex_board_info()->arm_core_banked_reads && !dap_sequences_ready()) ||
        !dap_write(DP_SELECT_W, (uint32_t)s_swd.ap << 24U)) {
        arm_dap_close_batch();
        return swd_fault();
    }
    return PROBER_STATUS_OK;
}

probex_status_t arm_dap_prepare_read_batch(uint32_t hz, uint8_t ap)
{
    if (arm_jtag_selected() || arm_dap_read_batch_matches(hz, ap))
        return PROBER_STATUS_OK;
    arm_dap_release_batch();
    return open_swd_ap(hz, ap, false, true);
}

#ifdef PROBEX_ENABLE_ARM_STRICT_DUMP
probex_status_t arm_dap_sample_regions_begin(uint32_t hz, uint8_t ap)
{
    arm_dap_release_batch();
    return open_swd_ap(hz, ap, false, true);
}

PROBER_DEBUG_RAMFUNC
probex_status_t arm_dap_sample_regions(const arm_dap_sample_window_t *windows, unsigned count,
                                      uint8_t *data)
{
    const unsigned burst = mem_ap_burst_words(s_swd.hz);
    for (unsigned i = 0U; i < count; ++i) {
        const unsigned words = windows[i].words;
        if (!mem_ap_read_words(windows[i].address, words, data, burst, false, NULL))
            return swd_fault();
        data += words * 4U;
    }
    /* Each TAR change follows a drained AP read. Check sticky status for the
     * completed set before letting the USB side consume it. */
    uint32_t ctrl_stat;
    return dap_word(DP_CTRL_STAT_R, &ctrl_stat) && !(ctrl_stat & DP_STICKY_ERRORS)
        ? PROBER_STATUS_OK : swd_fault();
}
#endif

probex_status_t arm_dap_sample_apv2_end(arm_dap_apv2_window_t *window, uint32_t base)
{
    /* In bank 1 a CSW write would instead write BD0 to target RAM.
     * SELECT1 is unchanged throughout the posted read stream. */
    probex_status_t status = PROBER_STATUS_OK;
    if (window->restore) {
        if (!s_swd.open || !s_swd.window || batch_safety() != PROBER_STATUS_OK ||
            !dap_write(DP_SELECT_W, base | 0xd00U)) {
            window->restore = false;
            status = swd_fault();
        } else {
            status = arm_dap_apv2_close(window);
        }
    }
    if (s_swd.open && status == PROBER_STATUS_OK && !window->failed)
        end_swd(SWD_RELEASE);
    else
        arm_dap_close_batch();
    return status;
}

probex_status_t arm_dap_sample_apv2_begin(arm_dap_apv2_window_t *window, uint32_t hz,
                                         uint64_t base, uint32_t address, bool banked)
{
    arm_dap_release_batch();
    if (!probex_board_swd_prepare_clock(hz) || probex_usb_protocol_reset_pending() || !probex_swd_start(hz))
        return PROBER_STATUS_UNAVAILABLE;
    s_swd.open = true;
    s_swd.hz = hz;
    s_swd.window = true;
    probex_status_t status = arm_dap_apv2_open(window, false, base);
    if (status == PROBER_STATUS_OK) {
        if (window->overrun)
            status = PROBER_STATUS_UNAVAILABLE;
        else if (!dap_write(AP_TAR_W, banked ? address & ~15U : address) ||
                 (banked && (!finish_swd_write() || !dap_write(DP_SELECT_W, (uint32_t)base | 0xd10U)))) {
            window->restore = false;
            status = swd_fault();
        }
    }
    if (status != PROBER_STATUS_OK) {
        /* A rejected mode can still leave a fully drained DP. */
        if (status != PROBER_STATUS_UNAVAILABLE)
            window->failed = true;
        (void)arm_dap_sample_apv2_end(window, (uint32_t)base);
    }
    return status;
}

probex_status_t arm_dap_sample_begin(uint32_t hz, uint8_t ap, uint32_t address)
{
    arm_dap_release_batch();
    if (arm_jtag_selected())
        return arm_jtag_sample_begin(ap, address);
    const probex_status_t status = open_swd_ap(hz, ap, false, false);
    if (status != PROBER_STATUS_OK)
        return status;
    if (!dap_write(AP_TAR_W, address)) {
        arm_dap_close_batch();
        return swd_fault();
    }
    return PROBER_STATUS_OK;
}

probex_status_t arm_dap_sample_banked_begin(uint32_t hz, uint8_t ap, uint32_t address)
{
    const probex_status_t status = arm_dap_sample_begin(hz, ap, address & ~15U);
    if (status != PROBER_STATUS_OK) {
        return status;
    }
    if (!finish_swd_write() || !dap_write(DP_SELECT_W, ((uint32_t)ap << 24U) | 0x10U)) {
        arm_dap_close_batch();
        return swd_fault();
    }
    return PROBER_STATUS_OK;
}

probex_status_t arm_dap_sample_flush(uint8_t data[4])
{
    if (arm_jtag_selected())
        return arm_jtag_sample_flush(data);
    uint32_t value, ctrl_stat;
    if (!dap_word(DP_RDBUFF_R, &value) ||
        !dap_word(DP_CTRL_STAT_R, &ctrl_stat) || (ctrl_stat & 0xb2U))
        return swd_fault();
    probex_store_le32(data, value);
    return PROBER_STATUS_OK;
}

PROBER_DEBUG_RAMFUNC
probex_status_t arm_dap_sample_post(uint8_t *previous)
{
    if (arm_jtag_selected())
        return arm_jtag_sample_post(previous);
    uint32_t value;
    const bool ok = s_swd.hz >= MEM_AP_FAST_SWD_MIN_HZ
        ? dap_burst(1U, NULL, (uint8_t *)&value, NULL)
        : dap_word(AP_DRW_R, &value);
    if (!ok)
        return swd_fault();
    if (previous)
        probex_store_le32(previous, value);
    return PROBER_STATUS_OK;
}

static __attribute__((noinline)) bool restore_sample_csw(uint8_t ap)
{
    return batch_safety() == PROBER_STATUS_OK && dap_write(DP_SELECT_W, (uint32_t)ap << 24U) &&
           dap_write(AP_CSW_W, s_swd.saved_csw) && finish_swd_write();
}

probex_status_t arm_dap_sample_end(uint8_t ap, bool park)
{
    if (arm_jtag_selected())
        return arm_jtag_sample_end(ap);
    if (!s_swd.open || !s_swd.sampling || ap != s_swd.ap)
        return PROBER_STATUS_INVALID_STATE;
    /* A banked capture leaves BD0 at offset zero. Select CSW first. */
    const bool restored = !g_arm_swd_error.sampled && (!s_swd.restore || restore_sample_csw(ap));
    if (!restored) {
        arm_dap_close_batch();
        return swd_fault();
    }
    end_swd(park ? SWD_PARK : SWD_RELEASE);
    return PROBER_STATUS_OK;
}

static __attribute__((optimize("Os")))
probex_status_t dap_memory(uint32_t hz, uint8_t ap, uint32_t address, unsigned words,
                                  const uint8_t *write_data, uint8_t *read_data, bool keep_open,
                                  bool rtt)
{
    if (arm_jtag_selected()) {
        if (!arm_jtag_active())
            return PROBER_STATUS_NOT_CONFIGURED;
        if (debug_transport_get_status().clock_hz != hz)
            return PROBER_STATUS_INVALID_ARGUMENT;
        return arm_jtag_memory(ap, address, words, write_data, read_data);
    }
    const bool write = write_data != NULL;
    if (s_swd.open) {
        if (s_swd.sampling || s_swd.window) {
            /* These windows have their own drain protocol. */
            arm_dap_close_batch();
        } else if (s_swd.hz != hz || s_swd.ap != ap) {
            arm_dap_release_batch();
        } else if (!rtt && s_swd.write != write) {
            /* RTT already drains posted accesses. Other callers can reuse
             * the word-increment CSW only in a retained, checked batch. */
            const bool can_change_direction = keep_open &&
                (dap_sequences_ready() || probex_board_info()->arm_core_banked_reads);
            if (!can_change_direction)
                arm_dap_release_batch();
        }
    }
    if (!s_swd.open) {
        const probex_status_t status = open_swd_ap(hz, ap, write, true);
        if (status != PROBER_STATUS_OK)
            return status;
    }

    s_swd.write = write;
    const unsigned burst_words = mem_ap_burst_words(hz);
    bool success = true;
    unsigned offset = 0U;
    uint32_t ctrl_stat = 0U;
    /* The final status covers this whole request. Never fuse only the
     * first window of a crossing access or drain a completed write twice. */
    const bool checked = probex_swd_transaction && words && words <= PROBEX_SWD_TRANSACTION_WORDS &&
                         words <= (MEM_AP_TAR_WINDOW_BYTES - address % MEM_AP_TAR_WINDOW_BYTES) / 4U &&
                         dap_sequences_ready();
    const bool single_read = !write && words == 1U && dap_sequences_ready();
    if (checked) {
        probex_swd_result_t result;
        success = !probex_usb_protocol_reset_pending() &&
                  probex_swd_transaction(PROBEX_SWD_MEMORY, address, words, write_data, &result);
        if (success) {
            ctrl_stat = result.status;
            if (!write && !(ctrl_stat & DP_STICKY_ERRORS) && !probex_usb_protocol_reset_pending())
                probex_memcpy(read_data, result.data, words * 4U);
        }
    }
    for (; !checked && success && offset < words;) {
        unsigned window_words = (MEM_AP_TAR_WINDOW_BYTES - (address % MEM_AP_TAR_WINDOW_BYTES)) / 4U;
        unsigned count = words - offset < window_words ? words - offset : window_words;
        if (single_read) {
            uint32_t value;
            success = dap_write(AP_TAR_W, address) && !probex_usb_protocol_reset_pending() &&
                      probex_swd_mem_sequence(AP_DRW_R, DP_CTRL_STAT_R, &value, &ctrl_stat);
            if (success && !(ctrl_stat & DP_STICKY_ERRORS))
                probex_store_le32(read_data, value);
        } else if (write_data && count == 1U && dap_sequences_ready()) {
            uint32_t tar = address;
            uint32_t value = probex_load_le32(write_data + offset * 4U);
            success = !probex_usb_protocol_reset_pending() && probex_swd_mem_sequence(AP_TAR_W, AP_DRW_W, &tar, &value);
        } else if (write_data && count >= 2U && probex_swd_write_window && dap_sequences_ready()) {
            success = !probex_usb_protocol_reset_pending() &&
                      probex_swd_write_window(address, count, write_data + offset * 4U);
        } else if (write_data) {
            success = dap_write(AP_TAR_W, address) &&
                      mem_ap_write_words(count, write_data + offset * 4U, burst_words, NULL);
        } else {
            success = mem_ap_read_words(address, count, read_data + offset * 4U, burst_words, rtt, NULL);
        }
        offset += count;
        address += count * 4U;
    }
    /* TAR writes stay in order with DRW writes. Drain before the status
     * read, which can discard outstanding posted writes. */
    if (success && !checked && !single_read)
        success = write_data ? dap_read_pair(DP_RDBUFF_R, DP_CTRL_STAT_R, &ctrl_stat)
                             : dap_word(DP_CTRL_STAT_R, &ctrl_stat);
    success = success && !(ctrl_stat & DP_STICKY_ERRORS);
    const bool cancelled = probex_usb_protocol_reset_pending();
    if (!success || cancelled) {
        arm_dap_close_batch();
        return cancelled ? PROBER_STATUS_CANCELLED : PROBER_STATUS_IO_FAULT;
    }
    if (!keep_open)
        arm_dap_release_batch();
    return PROBER_STATUS_OK;
}

/* A truncated or ignored high word must never redirect a block write. */
static probex_status_t apv2_high(arm_dap_apv2_window_t *window, uint32_t upper)
{
    batch_access_t access = {.jtag = window->jtag, .swd_overrun = window->overrun};
    uint32_t actual = 0;
    if (!batch_write(&access, AP_TAR_HIGH_W, upper) || !batch_complete_ap(&access, &actual) ||
        !batch_word(&access, AP_TAR_HIGH_R, &actual) || !batch_complete_ap(&access, &actual) ||
        !batch_check_status(&access)) {
        const bool restore = window->restore && access.wait_aborted;
        window->restore = false;
        return restore ? batch_wait_restore(&access, window->saved_csw) : access.status;
    }
    return actual == upper ? PROBER_STATUS_OK : PROBER_STATUS_IO_FAULT;
}


static probex_status_t apv2_window_failure(arm_dap_apv2_window_t *window, batch_access_t *access)
{
    window->failed = true;
    const bool restore = window->restore;
    window->restore = false;
    if (access->status == PROBER_STATUS_OK) {
#ifdef PROBEX_SWD_WINDOW_WAIT
        /* The boolean burst API also covers parity, reset and fault.
         * Only an explicitly reported terminal WAIT permits DAPABORT. */
        if (PROBEX_SWD_WINDOW_WAIT() && batch_safety() == PROBER_STATUS_OK) {
            access->status = PROBER_STATUS_BUSY;
            const probex_status_t abort = abort_pending_ap(0, NULL);
            access->wait_aborted = abort == PROBER_STATUS_OK;
            if (!access->wait_aborted) access->status = abort;
        } else
#endif
        {
            return swd_fault();
        }
    }
    return restore && access->wait_aborted ? batch_wait_restore(access, window->saved_csw) : access->status;
}

static probex_status_t apv2_swd_window(arm_dap_apv2_window_t *window, uint32_t address,
                                      unsigned count, const uint8_t *write, uint8_t *read, unsigned burst, bool last)
{
    if (window->overrun) {
        /* ORUNDETECT needs a data phase even for WAIT/FAULT. */
        for (unsigned i = 0; i < count; ++i) {
            uint32_t value = write ? probex_load_le32(write + 4U * i) : 0;
            probex_status_t status = arm_dap_apv2_word(window, address + i * 4U, &value, write != NULL);
            if (status != PROBER_STATUS_OK) return status;
            if (read) probex_store_le32(read + 4U * i, value);
        }
        return PROBER_STATUS_OK;
    }

    batch_access_t access = {0};
    if (write) {
        uint32_t unused;
        if (probex_swd_write_window && dap_sequences_ready()) {
            if (!probex_swd_write_window(address, count, write))
                return apv2_window_failure(window, &access);
        } else if (!dap_word_checked(AP_TAR_W, &address, &access.wait_aborted) ||
                   !mem_ap_write_words(count, write, burst, &access.wait_aborted)) {
            access.status = swd_fault();
            return apv2_window_failure(window, &access);
        }
        if (!batch_complete_ap(&access, &unused))
            return apv2_window_failure(window, &access);
    } else if (probex_board_info()->arm_mem_burst_all_rates && probex_swd_rtt_read_burst) {
        if (!probex_swd_rtt_read_burst(address, count, read))
            return apv2_window_failure(window, &access);
    } else if (!mem_ap_read_words(address, count, read, burst, false, &access.wait_aborted)) {
#ifdef PROBEX_ARM_APV2_BLOCK
        access.status = access.wait_aborted ? PROBER_STATUS_BUSY : swd_fault();
#else
        access.status = swd_fault();
#endif
        return apv2_window_failure(window, &access);
    }
    /* Posted reads have already drained RDBUFF. Keep one sticky check for
     * the portable read request and always fence writes before moving TAR. */
    if (!write && !last) return PROBER_STATUS_OK;
    return batch_check_status(&access) ? PROBER_STATUS_OK : access.status;
}

probex_status_t arm_dap_rtt_apv2_begin(arm_dap_apv2_window_t *window, uint32_t hz, uint64_t base)
{
    arm_dap_release_batch();
    const bool jtag = arm_jtag_selected();
    if (jtag) {
        if (!arm_jtag_dap_in_idle() || !arm_jtag_uses_protocol_v1())
            return PROBER_STATUS_UNAVAILABLE;
    } else if (!probex_board_swd_prepare_clock(hz) || !probex_swd_start(hz)) {
        return PROBER_STATUS_UNAVAILABLE;
    }

    probex_status_t status = apv2_open(window, jtag, base, true, false);
    if (status == PROBER_STATUS_OK && window->long_address &&
        (jtag || swd_checks_each_window()))
        status = apv2_high(window, 0U);
    /* Byte edges use the normal data phase. Refuse ORUNDETECT before
     * reading the ring rather than mixing two incompatible wire formats. */
    if (status == PROBER_STATUS_OK && window->overrun)
        status = PROBER_STATUS_UNAVAILABLE;
    if (status != PROBER_STATUS_OK) {
        if (status != PROBER_STATUS_UNAVAILABLE)
            window->failed = true;
        const probex_status_t cleanup = arm_dap_finish_apv2(window);
        if (cleanup != PROBER_STATUS_OK) return cleanup;
    }
    return status;
}

probex_status_t arm_dap_rtt_apv2_transfer(arm_dap_apv2_window_t *window, uint32_t hz, uint32_t address,
                                         unsigned words, const uint8_t *write, uint8_t *read)
{
    const unsigned burst = mem_ap_burst_words(hz);
    while (words) {
        const unsigned room = MEM_AP_TAR_WINDOW_BYTES - address % MEM_AP_TAR_WINDOW_BYTES;
        const unsigned count = MIN(words, room / 4U);
        probex_status_t status = batch_safety();
        if (status != PROBER_STATUS_OK)
            return status;
        status = window->jtag ? arm_jtag_apv2_window(address, count, write, read)
                              : apv2_swd_window(window, address, count, write, read, burst, true);
        if (status != PROBER_STATUS_OK)
            return status;
        words -= count;
        address += 4U * count;
        if (write)
            write += 4U * count;
        if (read)
            read += 4U * count;
    }
    return PROBER_STATUS_OK;
}

probex_status_t arm_dap_apv2_memory(uint32_t hz, bool jtag, uint64_t base, uint64_t address,
                                    unsigned words, const uint8_t *write, uint8_t *read)
{
    if (!!write == !!read || !words || words > ARM_DAP_MEMORY_MAX_WORDS ||
        (address & 3U) || address > UINT64_MAX - (4U * words - 1U) ||
        (base & 0xfffU) || (base >> 52U))
        return PROBER_STATUS_INVALID_ARGUMENT;
    arm_dap_release_batch();
    if (jtag) {
        if (!arm_jtag_active() || !arm_jtag_dap_in_idle()) return PROBER_STATUS_INVALID_STATE;
        if (!arm_jtag_uses_protocol_v1()) return PROBER_STATUS_UNAVAILABLE;
        if (debug_transport_get_status().clock_hz != hz) return PROBER_STATUS_INVALID_ARGUMENT;
    }
    if (!jtag && (!probex_board_swd_prepare_clock(hz) || !probex_swd_start(hz))) {
        return PROBER_STATUS_UNAVAILABLE;
    }

    arm_dap_apv2_window_t window;
    const bool require_long = address + 4U * (words - 1U) > UINT32_MAX;
    probex_status_t status = apv2_open(&window, jtag, base, true, require_long);

    /* SELECT/SELECT1 and CSW stay owned until close. Each 1 KiB window
     * starts with TAR and is drained before touching either half again. */
    const unsigned burst = mem_ap_burst_words(hz);
    const bool opened = status == PROBER_STATUS_OK;
    const bool verify_high = window.long_address && (jtag || require_long || swd_checks_each_window());
    bool high_valid = false, clear_high = false;
    uint32_t high = 0;
    while (status == PROBER_STATUS_OK && words) {
        if ((status = batch_safety()) != PROBER_STATUS_OK) break;
        const uint32_t low = (uint32_t)address;
        const unsigned room = (MEM_AP_TAR_WINDOW_BYTES - low % MEM_AP_TAR_WINDOW_BYTES) / 4U;
        const unsigned count = MIN(words, room);
        const uint32_t upper = address >> 32U;
        if (verify_high && (!high_valid || upper != high)) {
            clear_high = true;
            status = apv2_high(&window, upper);
            if (status != PROBER_STATUS_OK) break;
            high_valid = true;
            high = upper;
            clear_high = high != 0;
        }
        /* A target may increment across bit 31 even on the last DRW. */
        if (verify_high && low > UINT32_MAX - 4U * count) clear_high = true;
        const bool fence = count == words || verify_high || swd_checks_each_window();
        status = jtag ? arm_jtag_apv2_window(low, count, write, read)
                      : apv2_swd_window(&window, low, count, write, read, burst, fence);
        if (status != PROBER_STATUS_OK) break;
        words -= count;
        address += 4U * count;
        if (write) write += 4U * count;
        if (read) read += 4U * count;
    }

    /* Do not touch TAR_HIGH or CSW after an uncertain transfer. A clean
     * unsupported mode at open may still own a verified CSW restore. */
    if (status == PROBER_STATUS_OK && clear_high)
        status = apv2_high(&window, 0);
    if (opened && status != PROBER_STATUS_OK) {
        window.failed = true;
        window.restore = false;
    }
    const probex_status_t restore = arm_dap_finish_apv2(&window);
    if (status == PROBER_STATUS_OK) status = restore;
    if (jtag && status != PROBER_STATUS_OK && status != PROBER_STATUS_UNAVAILABLE)
        debug_transport_release();
    return status;
}

probex_status_t arm_dap_apv2_read(uint32_t hz, uint64_t base, uint32_t address, unsigned words, uint8_t *data)
{
    if (words > (UINT64_C(0x100000000) - address) / 4U)
        return PROBER_STATUS_INVALID_ARGUMENT;
    return arm_dap_apv2_memory(hz, false, base, address, words, NULL, data);
}
probex_status_t arm_dap_memory(uint32_t hz, uint8_t ap, uint32_t address, unsigned words,
                              const uint8_t *write_data, uint8_t *read_data, bool keep_open)
{
    return dap_memory(hz, ap, address, words, write_data, read_data, keep_open, false);
}

probex_status_t arm_dap_rtt_memory(uint32_t hz, uint8_t ap, uint32_t address, unsigned words,
                                  const uint8_t *write_data, uint8_t *read_data)
{
    return dap_memory(hz, ap, address, words, write_data, read_data, true, true);
}

static bool rtt_register(bool jtag, uint8_t request, uint32_t *value)
{
    return jtag ? arm_jtag_exchange(request, value) == ARM_JTAG_REPLY_OK : dap_word(request, value);
}

static bool rtt_read_csw(bool jtag, uint32_t *csw)
{
    *csw = 0U;
    uint32_t status;
    return rtt_register(jtag, AP_CSW_R, csw) &&
           (jtag || (dap_word(DP_RDBUFF_R, csw) && dap_word(DP_CTRL_STAT_R, &status) &&
                     !(status & DP_STICKY_ERRORS)));
}

__attribute__((optimize("Os")))
probex_status_t arm_dap_rtt_write_edge(uint32_t address, const uint8_t *data, unsigned bytes)
{
    const bool jtag = arm_jtag_selected();
    uint32_t saved_csw;
    if (!rtt_read_csw(jtag, &saved_csw) || !(saved_csw & 0x40U))
        goto failed;

    const uint32_t mode = (saved_csw & ~0x37U) | 0x10U;
    uint32_t value = mode;
    if (mode != saved_csw && (!rtt_register(jtag, AP_CSW_W, &value) || !rtt_read_csw(jtag, &value)))
        goto failed;
    /* A clean width rejection still owns CSW. A failed exchange does not
     * authorize another AP write or a replay of the RTT bytes. */
    const bool supported = (value & 0x77U) == 0x50U;
    if (supported) {
        if (!rtt_register(jtag, AP_TAR_W, &address))
            goto failed;
        for (unsigned i = 0U; i < bytes; ++i) {
            value = (uint32_t)data[i] * 0x01010101U;
            if (!rtt_register(jtag, AP_DRW_W, &value))
                goto failed;
        }
        if (!jtag && !finish_swd_write())
            goto failed;
    }
    if (mode != saved_csw && (!rtt_register(jtag, AP_CSW_W, &saved_csw) || (!jtag && !finish_swd_write())))
        goto failed;
    if (probex_usb_protocol_reset_pending())
        goto failed;
    return supported ? PROBER_STATUS_OK : PROBER_STATUS_UNAVAILABLE;

failed:
    if (jtag)
        arm_jtag_forget();
    else
        arm_dap_close_batch();
    return swd_fault();
}
#else
typedef int probex_tu_disabled_t;
#endif /* PROBEX_ENABLE_ARM */
