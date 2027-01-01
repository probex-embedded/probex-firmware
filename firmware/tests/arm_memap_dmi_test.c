/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "arm_memap_dmi.h"
#include "board_hal.h"
#include "cdc_uart_bridge.h"
#include "debug_transport.h"
#include "probex_memory.h"
#include "probex_protocol.h"
#include "riscv_debug.h"
#include "riscv_debug_internal.h"
#include "riscv_dtm.h"
#include "tunnel_control.h"
#include "tunnel_riscv_debug.h"

/* =========================================================================
 * Mock hardware & platform layer
 * ========================================================================= */

static probex_board_info_t s_board = {
    .cpu_clock_hz = 160000000U,
    .jtag_max_clock_hz = 20000000U,
    .arm_jtag_max_clock_hz = 20000000U,
    .swd_max_clock_hz = 20000000U,
    .swd_clock_bitmap_word0 = 0x001FFFFEU,
    .swd_clock_bitmap_word3 = 0x00000021U,
    .target_reset_supported = true,
    .arm_mem_burst_all_rates = true,
    .swd_burst_irq_safe = true,
};

static bool s_reset_low;
static uint32_t s_nrst_assert_count;
static bool s_usb_reset;
static uint32_t s_delay_us_total;
static uint32_t s_last_delay_us;

/* SWD / DP / AP#0 mock */
static bool s_swd_open;
static uint32_t s_swd_hz;
static uint32_t s_mock_dpidr = 0x2BA01477U;
static uint32_t s_dp_ctrl_stat;
static uint32_t s_dp_select;
static uint32_t s_dp_rdbuff;
static uint32_t s_ap_csw = 0x23000052U; /* DeviceEn=1, AddrInc=Single, Size=32 */
static uint32_t s_ap_tar;
static uint32_t s_swd_tar_writes;
static uint32_t s_swd_burst_calls;
static uint32_t s_swd_burst_words;
static bool s_swd_inject_fault;
static bool s_swd_inject_wait_on_burst;
static uint32_t s_dp_abort_count;
static uint32_t s_dp_last_abort;
static uint32_t s_swd_line_resets;

/* Mock DM 0.13 + target memory (for SBA & progbuf tests) */
static uint32_t s_dm_regs[128];
static uint32_t s_dm_sbdata0_reads;
static uint32_t s_dm_sbdata0_writes;
static uint32_t s_sba_mem[1024];
static uint32_t s_sba_addr;
static uint32_t s_sba_sbcs;
static uint32_t s_dm_sbcs_reads;
static uint32_t s_inject_sba_error_after_reads;
static uint32_t s_inject_sba_error_code;
static uint32_t s_s0_val = 0xCAFEBABEU;
static uint32_t s_dcsr_val = 0x40000003U;
static uint32_t s_misa_val = 0x40101105U; /* RV32IMAC (MXL=1) */
static uint32_t s_tselect_val;
static uint32_t s_tdata1_val = 0x28001041U; /* mcontrol, dmode=1, action=debug, M=1, exec=1 */
static uint32_t s_tdata2_val = 0x80001234U;
static uint32_t s_abstract_cmderr;
static uint32_t s_progbuf_exec_count;
static uint32_t s_fence_i_exec_count;
static bool s_dcsr_reject_abstract;
static bool s_all_csr_reject_abstract;
static uint8_t s_tdata3_progbuf_cmderr = 3U; /* 3=illegal insn, 2=unsupported */
static uint8_t s_tinfo_progbuf_cmderr = 3U;  /* 3=illegal insn, 2=unsupported, 0=return s_tinfo_val */
static uint32_t s_tinfo_val;
static uint32_t s_tselect_max = 8U;
static bool s_tdata1_keep_type2;
static bool s_mock_multi_hart;
static bool s_mock_hartreset_supported;
static bool s_mock_ndmreset_supported;
static uint32_t s_mock_selected_hart;
static bool s_hart_halted[2];
static bool s_hart_havereset[2];
static bool s_hart_reset_asserted[2];
static bool s_ndm_reset_asserted;

/* Event log for UnderReset sequencing */
enum {
    EV_NRST_LOW = 1,
    EV_NRST_HIGH = 2,
    EV_PWRUP = 3,
    EV_DMCTL_WRITE = 4,
    EV_DMSTAT_READ = 5,
    EV_DELAY = 6,
};

typedef struct mock_event {
    uint8_t kind;
    uint32_t val;
} mock_event_t;

static mock_event_t s_events[64];
static unsigned s_event_count;
static uint32_t s_dmstat_poll_countdown;

static void log_event(uint8_t kind, uint32_t val)
{
    if (s_event_count < sizeof(s_events) / sizeof(s_events[0])) {
        s_events[s_event_count].kind = kind;
        s_events[s_event_count].val = val;
        ++s_event_count;
    }
}

static void reset_mock_state(void)
{
    memset(s_dm_regs, 0, sizeof(s_dm_regs));
    memset(s_events, 0, sizeof(s_events));
    s_event_count = 0U;
    s_reset_low = false;
    s_nrst_assert_count = 0U;
    s_usb_reset = false;
    s_delay_us_total = 0U;
    s_last_delay_us = 0U;
    s_swd_open = false;
    s_swd_hz = 0U;
    s_dp_ctrl_stat = 0U;
    s_dp_select = 0U;
    s_dp_rdbuff = 0U;
    s_ap_csw = 0x23000052U;
    s_ap_tar = 0U;
    s_swd_tar_writes = 0U;
    s_swd_burst_calls = 0U;
    s_swd_burst_words = 0U;
    s_swd_inject_fault = false;
    s_swd_inject_wait_on_burst = false;
    s_dp_abort_count = 0U;
    s_dp_last_abort = 0U;
    s_swd_line_resets = 0U;
    s_dm_sbdata0_reads = 0U;
    s_dm_sbdata0_writes = 0U;
    s_dm_sbcs_reads = 0U;
    s_inject_sba_error_after_reads = 0U;
    s_inject_sba_error_code = 0U;
    s_sba_addr = 0U;
    s_sba_sbcs = (1UL << 29) | (32UL << 5) | (1UL << 2); /* sbversion=1, sbasize=32, sbaccess32 */
    s_dm_regs[DMI_DM_SBCS] = s_sba_sbcs;
    s_dm_regs[DMI_DM_ABSTRACTCS] = (16UL << 24) | 1UL; /* progbufsize=16, datacount=1 */
    s_dm_regs[DMI_DM_DMSTATUS] = DMSTATUS_AUTHENTICATED | DMSTATUS_VERSION_0_13 | DMSTATUS_ANYHALTED | DMSTATUS_ALLHALTED;
    s_dmstat_poll_countdown = 0U;
    s_s0_val = 0xCAFEBABEU;
    s_dcsr_val = 0x40000003U;
    s_misa_val = 0x40101105U;
    s_tselect_val = 0U;
    s_tdata1_val = 0x28001041U;
    s_tdata2_val = 0x80001234U;
    s_abstract_cmderr = 0U;
    s_progbuf_exec_count = 0U;
    s_fence_i_exec_count = 0U;
    s_dcsr_reject_abstract = false;
    s_all_csr_reject_abstract = false;
    s_tdata3_progbuf_cmderr = 3U;
    s_tinfo_progbuf_cmderr = 3U;
    s_tinfo_val = 0U;
    s_tselect_max = 8U;
    s_tdata1_keep_type2 = false;
    s_mock_multi_hart = false;
    s_mock_hartreset_supported = false;
    s_mock_ndmreset_supported = false;
    s_mock_selected_hart = 0U;
    memset(s_hart_halted, 0, sizeof(s_hart_halted));
    memset(s_hart_havereset, 0, sizeof(s_hart_havereset));
    memset(s_hart_reset_asserted, 0, sizeof(s_hart_reset_asserted));
    s_ndm_reset_asserted = false;
    for (uint32_t i = 0U; i < 1024U; ++i) {
        s_sba_mem[i] = 0x10000000U + i * 0x0101U;
    }
}

/* Mock DM read/write semantics */
static uint32_t mock_dm_read_reg(uint32_t dm_reg)
{
    if (dm_reg == DMI_DM_DMSTATUS) {
        if (s_mock_multi_hart) {
            const uint32_t h = s_mock_selected_hart & 1U;
            uint32_t st = DMSTATUS_AUTHENTICATED | DMSTATUS_VERSION_0_13;
            if (s_hart_halted[h]) {
                st |= DMSTATUS_ANYHALTED | DMSTATUS_ALLHALTED;
            } else {
                st |= DMSTATUS_ANYRUNNING | (1UL << 11); /* ALLRUNNING */
            }
            if (s_hart_havereset[h]) {
                st |= DMSTATUS_ANYHAVERESET | (1UL << 18); /* ALLHAVERESET */
            }
            log_event(EV_DMSTAT_READ, st);
            return st;
        }
        if (s_dmstat_poll_countdown > 0U) {
            --s_dmstat_poll_countdown;
            log_event(EV_DMSTAT_READ, DMSTATUS_AUTHENTICATED | DMSTATUS_VERSION_0_13 | DMSTATUS_ANYRUNNING);
            return DMSTATUS_AUTHENTICATED | DMSTATUS_VERSION_0_13 | DMSTATUS_ANYRUNNING;
        }
        uint32_t st = s_dm_regs[DMI_DM_DMSTATUS];
        log_event(EV_DMSTAT_READ, st);
        return st;
    }
    if (dm_reg == DMI_DM_SBDATA0) {
        uint32_t val = s_dm_regs[DMI_DM_SBDATA0];
        ++s_dm_sbdata0_reads;
        if (s_inject_sba_error_after_reads != 0U && s_dm_sbdata0_reads == s_inject_sba_error_after_reads) {
            s_sba_sbcs = (s_sba_sbcs & ~SBCS_SBERROR_MASK) | ((s_inject_sba_error_code & 7U) << 12);
            s_dm_regs[DMI_DM_SBCS] = s_sba_sbcs;
        }
        if (s_sba_sbcs & SBCS_SBREADONDATA) {
            if (s_sba_sbcs & SBCS_SBAUTOINCREMENT) {
                s_sba_addr += 4U;
            }
            uint32_t idx = (s_sba_addr - 0x20000000U) / 4U;
            assert(idx < 1024U && "SBA read overran buffer!");
            s_dm_regs[DMI_DM_SBDATA0] = s_sba_mem[idx];
        }
        return val;
    }
    if (dm_reg == DMI_DM_SBCS) {
        ++s_dm_sbcs_reads;
        return s_sba_sbcs;
    }
    if (dm_reg == DMI_DM_ABSTRACTCS) {
        return (16UL << 24) | ((s_abstract_cmderr & 7U) << 8) | 1UL;
    }
    return s_dm_regs[dm_reg];
}

static void mock_dm_write_reg(uint32_t dm_reg, uint32_t val)
{
    if (dm_reg == DMI_DM_DMCONTROL) {
        log_event(EV_DMCTL_WRITE, val);
        if (s_mock_multi_hart) {
            const uint32_t hartsel = (val >> 16U) & 1U;
            s_mock_selected_hart = hartsel;
            uint32_t stored = (val & ~(DMCONTROL_HARTSEL_MASK | DMCONTROL_ACKHAVERESET |
                                       DMCONTROL_SETRESETHALTREQ | DMCONTROL_CLRRESETHALTREQ)) |
                              (hartsel << 16U);
            if (!s_mock_hartreset_supported) {
                stored &= ~DMCONTROL_HARTRESET;
            }
            if (!s_mock_ndmreset_supported) {
                stored &= ~DMCONTROL_NDMRESET;
            }
            if ((val & DMCONTROL_ACKHAVERESET) != 0U) {
                s_hart_havereset[hartsel] = false;
            }
            if (s_mock_hartreset_supported) {
                if ((stored & DMCONTROL_HARTRESET) != 0U) {
                    s_hart_reset_asserted[hartsel] = true;
                } else if (s_hart_reset_asserted[hartsel]) {
                    s_hart_reset_asserted[hartsel] = false;
                    s_hart_havereset[hartsel] = true;
                    s_hart_halted[hartsel] = (stored & DMCONTROL_HALTREQ) != 0U;
                }
            }
            if (s_mock_ndmreset_supported) {
                if ((stored & DMCONTROL_NDMRESET) != 0U) {
                    s_ndm_reset_asserted = true;
                } else if (s_ndm_reset_asserted) {
                    s_ndm_reset_asserted = false;
                    for (unsigned h = 0U; h < 2U; ++h) {
                        s_hart_havereset[h] = true;
                        s_hart_halted[h] = (stored & DMCONTROL_HALTREQ) != 0U;
                    }
                }
            }
            s_dm_regs[dm_reg] = stored;
            return;
        }
        s_dm_regs[dm_reg] = val;
        return;
    }
    if (dm_reg == DMI_DM_SBCS) {
        uint32_t w1c = val & (SBCS_SBBUSYERROR | SBCS_SBERROR_MASK);
        s_sba_sbcs &= ~w1c;
        uint32_t rw_mask = (7U << SBCS_SBACCESS_SHIFT) | SBCS_AUTONOMOUS_MASK;
        s_sba_sbcs = (s_sba_sbcs & ~rw_mask) | (val & rw_mask);
        s_dm_regs[DMI_DM_SBCS] = s_sba_sbcs;
        return;
    }
    if (dm_reg == DMI_DM_SBADDRESS0) {
        s_sba_addr = val;
        s_dm_regs[dm_reg] = val;
        if (s_sba_sbcs & SBCS_SBREADONADDR) {
            uint32_t idx = (s_sba_addr - 0x20000000U) / 4U;
            assert(idx < 1024U && "SBA SBADDRESS0 read out of bounds!");
            s_dm_regs[DMI_DM_SBDATA0] = s_sba_mem[idx];
        }
        return;
    }
    if (dm_reg == DMI_DM_SBDATA0) {
        ++s_dm_sbdata0_writes;
        s_dm_regs[DMI_DM_SBDATA0] = val;
        uint32_t idx = (s_sba_addr - 0x20000000U) / 4U;
        assert(idx < 1024U && "SBA write out of bounds!");
        s_sba_mem[idx] = val;
        if (s_sba_sbcs & SBCS_SBAUTOINCREMENT) {
            s_sba_addr += 4U;
        }
        return;
    }
    if (dm_reg == DMI_DM_ABSTRACTCS) {
        s_abstract_cmderr &= ~((val & ABSTRACTCS_CMDERR_MASK) >> 8);
        return;
    }
    if (dm_reg == DMI_DM_COMMAND) {
        bool postexec = (val & COMMAND_POSTEXEC) != 0U;
        bool transfer = (val & COMMAND_TRANSFER) != 0U;
        bool is_write = (val & COMMAND_WRITE) != 0U;
        uint16_t regno = (uint16_t)(val & 0xFFFFU);
        if (transfer) {
            if (regno == GPR_S0_ABSTRACT_REGNO) {
                if (is_write) {
                    s_s0_val = s_dm_regs[DMI_DM_DATA0];
                } else {
                    s_dm_regs[DMI_DM_DATA0] = s_s0_val;
                }
            } else if ((s_all_csr_reject_abstract && regno < 0x1000U) ||
                       (regno == CSR_DCSR && s_dcsr_reject_abstract)) {
                s_abstract_cmderr = 2U; /* not supported */
                return;
            } else if (regno == CSR_DCSR) {
                if (is_write) {
                    s_dcsr_val = s_dm_regs[DMI_DM_DATA0];
                } else {
                    s_dm_regs[DMI_DM_DATA0] = s_dcsr_val;
                }
            }
        }
        if (postexec) {
            ++s_progbuf_exec_count;
            uint32_t insn = s_dm_regs[DMI_DM_PROGBUF0];
            assert(s_dm_regs[DMI_DM_PROGBUF0 + 1U] == RISCV_INSN_EBREAK);
            if (insn == RISCV_INSN_FENCE_I) {
                ++s_fence_i_exec_count;
            } else if (insn == (((uint32_t)CSR_DCSR << 20) | 0x00002473UL)) {
                /* csrrs s0, dcsr, x0 */
                s_s0_val = s_dcsr_val;
            } else if (insn == (((uint32_t)CSR_DCSR << 20) | 0x00041073UL)) {
                /* csrrw x0, dcsr, s0 */
                s_dcsr_val = s_s0_val;
            } else if (insn == (((uint32_t)CSR_MISA << 20) | 0x00002473UL)) {
                s_s0_val = s_misa_val;
            } else if (insn == (((uint32_t)CSR_TSELECT << 20) | 0x00002473UL)) {
                s_s0_val = s_tselect_val;
            } else if (insn == (((uint32_t)CSR_TSELECT << 20) | 0x00041073UL)) {
                s_tselect_val = (s_s0_val < s_tselect_max) ? s_s0_val : (s_tselect_max - 1U);
            } else if (insn == (((uint32_t)CSR_TDATA1 << 20) | 0x00002473UL)) {
                s_s0_val = s_tdata1_val;
            } else if (insn == (((uint32_t)CSR_TDATA1 << 20) | 0x00041073UL)) {
                s_tdata1_val = (s_tdata1_keep_type2 && (s_s0_val == 0U)) ? 0x20000000U : s_s0_val;
            } else if (insn == (((uint32_t)CSR_TDATA2 << 20) | 0x00002473UL)) {
                s_s0_val = s_tdata2_val;
            } else if (insn == (((uint32_t)CSR_TDATA2 << 20) | 0x00041073UL)) {
                s_tdata2_val = s_s0_val;
            } else if (insn == (((uint32_t)CSR_TDATA3 << 20) | 0x00002473UL) ||
                       insn == (((uint32_t)CSR_TDATA3 << 20) | 0x00041073UL)) {
                /* Optional CSR tdata3 (0x7A3) absent on AG32. */
                s_abstract_cmderr = s_tdata3_progbuf_cmderr;
            } else if (insn == (((uint32_t)CSR_TINFO << 20) | 0x00002473UL)) {
                if (s_tinfo_progbuf_cmderr != 0U) {
                    s_abstract_cmderr = s_tinfo_progbuf_cmderr;
                } else {
                    s_s0_val = s_tinfo_val;
                }
            } else {
                s_abstract_cmderr = 3U; /* exception */
            }
        }
        return;
    }
    s_dm_regs[dm_reg] = val;
}

/* =========================================================================
 * Required platform / board / HAL stubs
 * ========================================================================= */

const probex_board_info_t *probex_board_info(void) { return &s_board; }
bool probex_board_voltage_matched_for_debug(void) { return true; }
bool probex_usb_protocol_reset_pending(void) { return s_usb_reset; }
void probex_pal_delay_us(uint32_t us)
{
    s_last_delay_us = us;
    s_delay_us_total += us;
    log_event(EV_DELAY, us);
}
uint32_t probex_pal_cycles_hz(void) { return 1000000U; }
uint32_t probex_pal_timer_hz(void) { return 1000000U; }
bool probex_pal_fault_read(uint32_t *c, uint32_t *p, uint32_t *v, bool clr)
{
    (void)c; (void)p; (void)v; (void)clr;
    return false;
}
void probex_usb_get_diagnostics(probex_usb_diagnostics_t *d) { memset(d, 0, sizeof(*d)); }
void probex_usb_poll_during_transfer(void) {}
void probex_watchdog_progress(void) {}

bool probex_board_target_reset(uint8_t op, bool *asserted)
{
    if (op == 1U) {
        s_reset_low = true;
        ++s_nrst_assert_count;
        log_event(EV_NRST_LOW, 0U);
    } else if (op == 2U) {
        s_reset_low = false;
        log_event(EV_NRST_HIGH, 0U);
    }
    if (asserted != NULL) {
        *asserted = s_reset_low;
    }
    return true;
}

void probex_board_target_reset_release(void)
{
    if (s_reset_low) {
        s_reset_low = false;
        log_event(EV_NRST_HIGH, 0U);
    }
}

void probex_board_debug_pins_clear_park(void) {}
bool probex_swd_rate_supported(uint32_t hz) { return hz > 0U && hz <= s_board.swd_max_clock_hz; }
bool probex_swd_start(uint32_t hz) { s_swd_open = true; s_swd_hz = hz; return true; }
void probex_swd_stop(void) { s_swd_open = false; s_swd_hz = 0U; }
bool probex_swd_sequence(unsigned bits, bool drive, uint64_t tx, uint64_t *rx)
{
    (void)drive; (void)rx;
    if (bits == 16U && tx == 0xE79EU) {
        ++s_swd_line_resets;
    }
    return s_swd_open;
}

bool probex_swd_exchange(uint8_t request, uint32_t *data, uint8_t *ack, uint8_t *retries)
{
    if (retries != NULL) {
        *retries = 0U;
    }
    if (!s_swd_open || s_swd_inject_fault) {
        *ack = 0U;
        return false;
    }
    *ack = 1U;
    switch (request) {
    case 0x02U: /* DP_DPIDR_R */
        *data = s_mock_dpidr;
        return true;
    case 0x00U: /* DP_ABORT_W */
        ++s_dp_abort_count;
        s_dp_last_abort = *data;
        s_dp_ctrl_stat &= ~0xB2UL;
        return true;
    case 0x04U: /* DP_CTRL_STAT_W */
        s_dp_ctrl_stat = *data;
        if ((*data & 0x50000000UL) == 0x50000000UL) {
            s_dp_ctrl_stat |= 0xA0000000UL;
            log_event(EV_PWRUP, s_dp_ctrl_stat);
        }
        return true;
    case 0x06U: /* DP_CTRL_STAT_R */
        *data = s_dp_ctrl_stat;
        return true;
    case 0x08U: /* DP_SELECT_W */
        s_dp_select = *data;
        return true;
    case 0x0EU: /* DP_RDBUFF_R */
        *data = s_dp_rdbuff;
        return true;
    case 0x03U: /* AP_CSW_R */
        assert(s_dp_select == 0U);
        s_dp_rdbuff = s_ap_csw;
        *data = 0U;
        return true;
    case 0x01U: /* AP_CSW_W */
        assert(s_dp_select == 0U);
        s_ap_csw = *data;
        return true;
    case 0x05U: /* AP_TAR_W */
        assert(s_dp_select == 0U);
        s_ap_tar = *data;
        ++s_swd_tar_writes;
        return true;
    case 0x0FU: /* AP_DRW_R */
        assert(s_dp_select == 0U && (s_ap_csw & 0x37U) == 0x02U);
        assert((s_ap_tar & 3U) == 0U);
        *data = s_dp_rdbuff;
        s_dp_rdbuff = mock_dm_read_reg(s_ap_tar / 4U);
        return true;
    case 0x0DU: /* AP_DRW_W */
        assert(s_dp_select == 0U && (s_ap_csw & 0x37U) == 0x02U);
        assert((s_ap_tar & 3U) == 0U);
        mock_dm_write_reg(s_ap_tar / 4U, *data);
        return true;
    default:
        *ack = 4U;
        return true;
    }
}

bool probex_swd_mem_ap_burst(unsigned words, const uint8_t *write_data, uint8_t *read_data, bool *wait)
{
    *wait = false;
    if (!s_swd_open || s_swd_inject_wait_on_burst) {
        *wait = s_swd_inject_wait_on_burst;
        return false;
    }
    assert(s_dp_select == 0U && (s_ap_csw & 0x37U) == 0x02U);
    ++s_swd_burst_calls;
    s_swd_burst_words += words;
    if (write_data != NULL) {
        assert(((uintptr_t)write_data & 3U) == 0U);
        for (unsigned i = 0U; i < words; ++i) {
            mock_dm_write_reg(s_ap_tar / 4U, probex_load_le32(write_data + (size_t)i * 4U));
        }
        return true;
    }
    assert(((uintptr_t)read_data & 3U) == 0U);
    for (unsigned i = 0U; i < words; ++i) {
        uint32_t prev = s_dp_rdbuff;
        s_dp_rdbuff = mock_dm_read_reg(s_ap_tar / 4U);
        probex_store_le32(read_data + (size_t)i * 4U, prev);
    }
    return true;
}

/* Stubs for unrelated subsystems pulled in by tunnel_control.c / debug_transport.c */
bool jtag_gpio_is_available(void) { return true; }
bool jtag_gpio_acquire(uint32_t hz, bool arm) { (void)hz; (void)arm; return false; }
void jtag_gpio_release(void) {}
void jtag_gpio_emergency_disable(void) {}
uint32_t jtag_gpio_get_clock_hz(void) { return 0U; }
uint32_t jtag_gpio_get_cpu_clock_hz(void) { return 160000000U; }
void jtag_gpio_get_supported_frequency_bitmap(uint32_t w[4]) { memset(w, 0, 16U); }
const jtag_tap_backend_t *jtag_gpio_tap_backend(void) { return NULL; }
bool jtag_gpio_bind_dmi_stream_backend(jtag_dmi_stream_backend_t *b) { (void)b; return false; }
bool jtag_gpio_execute(const uint8_t *c, uint8_t *t, size_t n) { (void)c; (void)t; (void)n; return false; }
bool jtag_gpio_sequence(const uint8_t *tdi, uint8_t *tdo, size_t n, bool tms, bool *h)
{
    (void)tdi; (void)tdo; (void)n; (void)tms; *h = false; return false;
}
bool jtag_gpio_shift(const uint8_t *tdi, uint8_t *tdo, size_t n, bool tms)
{
    (void)tdi; (void)tdo; (void)n; (void)tms; return false;
}
bool jtag_gpio_clock(bool tms, bool tdi) { (void)tms; (void)tdi; return false; }
bool jtag_gpio_repeat(bool tms, bool tdi, size_t n) { (void)tms; (void)tdi; (void)n; return false; }
void jtag_gpio_set_compatibility_shifts(bool en) { (void)en; }
bool cjtag_gpio_is_available(void) { return false; }
bool cjtag_gpio_acquire(uint32_t hz) { (void)hz; return false; }
void cjtag_gpio_release(void) {}
void cjtag_gpio_emergency_disable(void) {}
uint32_t cjtag_gpio_get_clock_hz(void) { return 0U; }
void cjtag_gpio_get_supported_frequency_bitmap(uint32_t w[4]) { memset(w, 0, 16U); }
const jtag_tap_backend_t *cjtag_gpio_tap_backend(void) { return NULL; }
bool cjtag_gpio_bind_dmi_stream_backend(jtag_dmi_stream_backend_t *b) { (void)b; return false; }
bool cjtag_gpio_execute(const uint8_t *c, uint8_t *t, size_t n) { (void)c; (void)t; (void)n; return false; }
void cjtag_gpio_bind_continuous_scanner(jtag_dmi_stream_backend_t *b, bool c) { (void)b; (void)c; }
void arm_jtag_forget(void) {}
bool arm_jtag_uses_protocol_v1(void) { return false; }
void cdc_uart_bridge_reset(void) {}
void cdc_uart_bridge_get_stats(cdc_uart_bridge_stats_t *s) { memset(s, 0, sizeof(*s)); }
static bool active_stream;
probex_status_t probex_board_bootloader_status(probex_bootloader_t d)
{
    return d == PROBEX_BOOTLOADER_WCH_IAP ? PROBER_STATUS_OK : PROBER_STATUS_UNAVAILABLE;
}
bool probex_board_get_voltage_status(probex_board_voltage_status_t *v) { memset(v, 0, sizeof(*v)); return false; }
probex_voltage_preset_t probex_board_get_voltage_preset(void) { return PROBEX_VOLTAGE_3V3; }
probex_status_t probex_board_set_voltage_preset(probex_voltage_preset_t p, bool *r)
{
    (void)p; *r = false; return PROBER_STATUS_UNAVAILABLE;
}
uint16_t tunnel_enum_body(uint8_t *b) { (void)b; return 0U; }
uint32_t tunnel_parser_rx_copy_fallbacks(void) { return 0U; }
bool tunnel_riscv_debug_stream_active(void) { return false; }
bool tunnel_riscv_debug_paced_sample_active(void) { return false; }
bool tunnel_riscv_debug_any_stream_active(void) { return active_stream; }
void tunnel_riscv_debug_abort_stream(uint8_t s, uint8_t op) { (void)s; (void)op; }
bool probex_stream_owns_debug_batch(void) { return false; }
void probex_stream_reset(void) {}

/* Stubs required by riscv_dtm_batch.c / riscv_debug.c */
probex_status_t wch_sdi_acquire(uint32_t hz) { (void)hz; return PROBER_STATUS_UNAVAILABLE; }
void wch_sdi_release(void) {}
bool wch_sdi_rvswd_narrow_reply(void) { return false; }
bool wch_sdi_can_bypass_read(void) { return false; }
bool wch_sdi_can_bypass_write(void) { return false; }
bool wch_sdi_can_batch_data0(void) { return false; }
probex_status_t wch_sdi_exchange(uint8_t a, uint32_t w, uint32_t *r) { (void)a; (void)w; (void)r; return PROBER_STATUS_UNAVAILABLE; }
probex_status_t wch_rvswd_acquire(uint32_t hz, bool l, bool n) { (void)hz; (void)l; (void)n; return PROBER_STATUS_UNAVAILABLE; }
void probex_wch_rvswd_stop(void) {}
probex_status_t wch_rvswd_exchange(uint8_t a, uint32_t w, uint32_t *r) { (void)a; (void)w; (void)r; return PROBER_STATUS_UNAVAILABLE; }
probex_status_t wch_rvswd_data1_triple(uint32_t d[2], bool w, uint32_t *cs) { (void)d; (void)w; (void)cs; return PROBER_STATUS_UNAVAILABLE; }
bool probex_board_swd_prepare_clock(uint32_t hz) { (void)hz; return true; }
bool probex_swd_start_sequence(uint32_t hz) { return probex_swd_start(hz); }
bool probex_swd_transfer(uint32_t hz, bool s, uint8_t r, uint32_t *d, uint8_t *a)
{
    (void)hz; (void)s; (void)r; (void)d; (void)a; return false;
}
bool probex_board_jtag_clock_supported(uint32_t hz) { (void)hz; return false; }
void probex_board_jtag_get_supported_frequency_bitmap(uint32_t w[4]) { memset(w, 0, 16U); }
bool probex_board_jtag_clock_sample(bool a, bool b, uint32_t c, uint32_t d, bool *e)
{
    (void)a; (void)b; (void)c; (void)d; (void)e; return false;
}
bool probex_board_jtag_repeat(bool a, bool b, size_t c, uint32_t d, uint32_t e)
{
    (void)a; (void)b; (void)c; (void)d; (void)e; return false;
}
bool probex_board_jtag_execute(const uint8_t *a, uint8_t *b, size_t c, uint32_t d, uint32_t e)
{
    (void)a; (void)b; (void)c; (void)d; (void)e; return false;
}
bool probex_board_jtag_scan_dr_41_idle(const uint8_t a[6], uint8_t b[6], uint32_t c, uint32_t d, uint32_t e)
{
    (void)a; (void)b; (void)c; (void)d; (void)e; return false;
}
bool probex_board_jtag_bind_dmi_stream_backend(uint32_t a, jtag_dmi_stream_backend_t *b)
{
    (void)a; (void)b; return false;
}
uint32_t probex_board_jtag_half_period_cycles(uint32_t hz) { (void)hz; return 10U; }
bool wch_rvswd_data1_available(void) { return false; }
probex_status_t probex_wch_sdi_data0_batch(uint32_t *r, const uint8_t *w, size_t c, uint32_t *cs)
{
    (void)r; (void)w; (void)c; (void)cs;
    return PROBER_STATUS_UNAVAILABLE;
}
bool jtag_gpio_rtt_read_sba(uint8_t tdo[6], uint32_t idle) { (void)tdo; (void)idle; return false; }
uint32_t probex_wire_jtag_periodic_batch(const struct debug_transport_dmi_stream *s,
    const struct debug_dmi_sample_region *r, uint8_t rc, uint16_t w, uint8_t wi,
    uint8_t *rec, uint32_t st, uint16_t c, uint32_t i, uint32_t p, bool *late)
{
    (void)s; (void)r; (void)rc; (void)w; (void)wi; (void)rec; (void)st; (void)c; (void)i; (void)p; (void)late;
    return 0U;
}
uint64_t probex_wire_jtag_sba_burst(const uint8_t *w, uint8_t *r, size_t c, uint32_t h, uint32_t i,
                                    const struct debug_transport_dmi_stream *s,
                                    const _Atomic uint32_t *ag, uint32_t ep)
{
    (void)w; (void)r; (void)c; (void)h; (void)i; (void)s; (void)ag; (void)ep;
    return 0U;
}
bool probex_wire_jtag_prepare(uint32_t hz) { (void)hz; return false; }
bool probex_wire_jtag_execute(const uint8_t *c, uint8_t *t, size_t n, uint32_t hz)
{
    (void)c; (void)t; (void)n; (void)hz; return false;
}
bool probex_wire_jtag_dmi_full(const uint8_t a[6], uint8_t b[6], uint32_t i)
{
    (void)a; (void)b; (void)i; return false;
}
uint64_t probex_wire_jtag_dmi_data(uint32_t a, uint32_t b, uint32_t i)
{
    (void)a; (void)b; (void)i; return 0U;
}
uint32_t probex_wire_jtag_dmi_status(uint32_t a, uint32_t b, uint32_t i)
{
    (void)a; (void)b; (void)i; return 0U;
}
uint32_t probex_wire_jtag_dmi_status_word(const uint8_t *d, uint32_t h, uint32_t i)
{
    (void)d; (void)h; (void)i; return 0U;
}
uint32_t probex_wire_jtag_rtt_read(const struct debug_transport_dmi_stream *s, uint8_t *d, size_t n)
{
    (void)s; (void)d; (void)n; return 0U;
}
probex_status_t arm_jtag_batch_word(uint8_t r, uint32_t *v, bool *f) { (void)r; (void)v; (void)f; return PROBER_STATUS_UNAVAILABLE; }
probex_status_t arm_jtag_mem_scan(uint32_t a, bool r, uint32_t *v) { (void)a; (void)r; (void)v; return PROBER_STATUS_UNAVAILABLE; }
bool probex_wire_arm_jtag_active(void) { return false; }
bool probex_wire_arm_jtag_start(uint32_t hz) { (void)hz; return false; }
void probex_wire_arm_jtag_stop(void) {}
unsigned probex_wire_arm_jtag_mem_batch(bool b, unsigned w, const uint8_t *wr, uint8_t *rd, unsigned id, uint8_t *ack)
{
    (void)b; (void)w; (void)wr; (void)rd; (void)id; (void)ack; return 0U;
}
bool probex_wire_arm_jtag_execute(const uint8_t *c, uint8_t *t, size_t n) { (void)c; (void)t; (void)n; return false; }
bool probex_arm_jtag_scan(uint64_t r, bool b, bool c, uint64_t *resp) { (void)r; (void)b; (void)c; (void)resp; return false; }
bool probex_board_debug_pins_acquire(uint32_t hz) { (void)hz; return false; }
void probex_board_debug_pins_release(void) {}
void probex_board_debug_pins_emergency_disable(void) {}
void probex_wire_emergency_disable(void) {}
probex_status_t tunnel_arm_native_handle(const tunnel_frame_t *req, tunnel_reply_t *rep) { (void)req; (void)rep; return PROBER_STATUS_UNAVAILABLE; }
uint32_t tunnel_arm_native_actions(void) { return 0U; }

/* =========================================================================
 * Tests
 * ========================================================================= */

static void test_enum_debug_transports(void)
{
    probex_session_t session = { .hello_complete = true, .host_max_rx_body = 512U };
    tunnel_frame_t req = { .tunnel_id = PROBER_TUNNEL_CONTROL, .opcode = 0x20U, .body_length = 0U };
    tunnel_reply_t reply;

    assert(DEBUG_TRANSPORT_ARM_MEMAP_DMI == 0x07);
    assert(debug_transport_is_direct_dmi(DEBUG_TRANSPORT_ARM_MEMAP_DMI));
    assert(debug_transport_is_direct_dmi(DEBUG_TRANSPORT_WCH_SDI));
    assert(debug_transport_is_direct_dmi(DEBUG_TRANSPORT_WCH_RVSWD));
    assert(!debug_transport_is_direct_dmi(DEBUG_TRANSPORT_JTAG_GPIO));

    /* SWD-capable board must auto-advertise kind 0x07. */
    s_board.swd_max_clock_hz = 20000000U;
    s_board.target_reset_supported = true;
    memset(&reply, 0, sizeof(reply));
    assert(tunnel_control_handle(&session, &req, &reply) == PROBER_STATUS_OK);
    assert(reply.body[0] == 7U);
    assert(reply.body_length == 4U + 24U * 7U);
    const uint8_t *entry = reply.body + 4U + 24U * 6U;
    assert(entry[0] == DEBUG_TRANSPORT_ARM_MEMAP_DMI);
    assert(entry[1] == 1U);
    assert(entry[2] == 0x09U); /* bit 0 (direct DMI) | bit 3 (target reset) */
    assert(probex_load_le32(entry + 4U) == 20000000U);
    assert(probex_load_le32(entry + 8U) == s_board.swd_clock_bitmap_word0);
    assert(probex_load_le32(entry + 20U) == s_board.swd_clock_bitmap_word3);

    /* Non-SWD board must report kind 0x07 unavailable. */
    s_board.swd_max_clock_hz = 0U;
    memset(&reply, 0, sizeof(reply));
    assert(tunnel_control_handle(&session, &req, &reply) == PROBER_STATUS_OK);
    entry = reply.body + 4U + 24U * 6U;
    assert(entry[0] == DEBUG_TRANSPORT_ARM_MEMAP_DMI);
    assert(entry[1] == 0U);
    assert(probex_load_le32(entry + 4U) == 0U);
    s_board.swd_max_clock_hz = 20000000U;

    /* GET_NATIVE_DEBUG_CAPS must set bit (0x07 - 1) = 6 in body[2] when RV32 native enabled. */
    uint32_t words[4] = {0};
    debug_transport_get_supported_frequency_bitmap(DEBUG_TRANSPORT_ARM_MEMAP_DMI, words);
    assert(words[0] == s_board.swd_clock_bitmap_word0);
    assert(words[3] == s_board.swd_clock_bitmap_word3);
    printf("  [PASS] test_enum_debug_transports\n");
}

static void test_tar_cache_and_generic_dpidr(void)
{
    uint32_t val = 0U;
    arm_memap_dmi_stats_t st;

    /* 1) AG32 DPIDR 0x2BA01477 */
    reset_mock_state();
    s_mock_dpidr = 0x2BA01477U;
    debug_transport_init();
    assert(debug_transport_configure(DEBUG_TRANSPORT_ARM_MEMAP_DMI, 20000000U) == PROBER_STATUS_OK);
    assert(s_swd_line_resets == 1U);
    assert((s_ap_csw & 0x37U) == 0x02U); /* 32-bit, AddrInc=Off */
    assert((s_ap_csw & 0xFF000000U) == 0x23000000U); /* protection bits preserved */
    assert(arm_memap_dmi_dpidr() == 0x2BA01477U);

    riscv_dtm_info_t info;
    assert(riscv_dtm_get_info(&info) == PROBER_STATUS_OK);
    assert(info.idcode == 0x2BA01477U && info.abits == 7U && info.version == 1U);

    /* dm_reg * 4 mapping & TAR cache hit */
    s_dm_regs[0x10] = 0x00000001U;
    assert(riscv_dtm_dmi_read(0x10U, &val, NULL) == PROBER_STATUS_OK && val == 0x00000001U);
    assert(s_ap_tar == 0x40U);
    assert(s_swd_tar_writes == 1U);
    assert(riscv_dtm_dmi_read(0x10U, &val, NULL) == PROBER_STATUS_OK && val == 0x00000001U);
    assert(riscv_dtm_dmi_write(0x10U, 0x00000001U, NULL) == PROBER_STATUS_OK);
    arm_memap_dmi_get_stats(&st);
    assert(st.tar_writes == 1U && st.tar_hits == 2U);

    /* Different reg updates TAR */
    assert(riscv_dtm_dmi_read(0x11U, &val, NULL) == PROBER_STATUS_OK);
    assert(s_ap_tar == 0x44U && s_swd_tar_writes == 2U);

    /* Cache invalidation on reset/error forces TAR rewrite */
    riscv_dtm_invalidate();
    assert(riscv_dtm_dmi_read(0x11U, &val, NULL) == PROBER_STATUS_OK);
    assert(s_swd_tar_writes == 3U);

    /* Error path invalidates TAR cache */
    s_swd_inject_fault = true;
    assert(riscv_dtm_dmi_read(0x11U, &val, NULL) == PROBER_STATUS_IO_FAULT);
    arm_memap_dmi_get_stats(&st);
    assert(!st.tar_valid);
    s_swd_inject_fault = false;
    assert(riscv_dtm_dmi_read(0x11U, &val, NULL) == PROBER_STATUS_OK);
    assert(s_swd_tar_writes == 4U);

    /* 2) Generic non-AG32 DPIDR 0x1BA02477 must also work with zero special casing */
    debug_transport_release();
    reset_mock_state();
    s_mock_dpidr = 0x1BA02477U;
    assert(debug_transport_configure(DEBUG_TRANSPORT_ARM_MEMAP_DMI, 10000000U) == PROBER_STATUS_OK);
    assert(arm_memap_dmi_dpidr() == 0x1BA02477U);
    debug_transport_release();
    printf("  [PASS] test_tar_cache_and_generic_dpidr\n");
}

static void test_sbadata0_burst(void)
{
    uint8_t wr_buf[128U * 4U + 1U];
    uint8_t rd_buf[128U * 4U + 1U];
    uint8_t *wr_unaligned = wr_buf + 1U;
    uint8_t *rd_unaligned = rd_buf + 1U;
    for (uint32_t i = 0U; i < 128U; ++i) {
        probex_store_le32(wr_unaligned + i * 4U, 0xA5A50000U | i);
    }

    reset_mock_state();
    debug_transport_init();
    assert(debug_transport_configure(DEBUG_TRANSPORT_ARM_MEMAP_DMI, 20000000U) == PROBER_STATUS_OK);
    assert(riscv_debug_get_info(NULL) == PROBER_STATUS_OK);

    /* Unaligned SBA write 128 words staged cleanly in a single 256-word chunk */
    s_swd_tar_writes = 0U;
    s_swd_burst_calls = 0U;
    s_dm_sbdata0_writes = 0U;
    assert(riscv_debug_write_memory_sba(0x20000000U, 4U, wr_unaligned, 128U * 4U) == PROBER_STATUS_OK);
    assert(s_dm_sbdata0_writes == 128U);
    assert(s_swd_burst_calls == 1U);
    assert(s_ap_tar == 0xE0U || s_ap_tar == 0xF0U);
    for (uint32_t i = 0U; i < 128U; ++i) {
        assert(s_sba_mem[i] == (0xA5A50000U | i));
    }

    /* Unaligned SBA read 128 words: 1 prime + 1 staged 127-word burst, zero overrun */
    memset(rd_buf, 0, sizeof(rd_buf));
    s_swd_burst_calls = 0U;
    s_dm_sbdata0_reads = 0U;
    assert(riscv_debug_read_memory_sba(0x20000000U, 4U, rd_unaligned, 128U * 4U) == PROBER_STATUS_OK);
    assert(s_dm_sbdata0_reads == 128U);
    assert(s_swd_burst_calls == 2U); /* 1 prime + 1x 127-word chunk */
    assert(memcmp(wr_unaligned, rd_unaligned, 128U * 4U) == 0);

    /* WAIT during burst sends DP ABORT and invalidates TAR cache */
    s_swd_inject_wait_on_burst = true;
    uint32_t done = 0U;
    assert(arm_memap_dmi_burst(0x3CU, 16U, wr_buf, NULL, &done) == PROBER_STATUS_BUSY);
    assert(s_dp_abort_count >= 1U);
    assert((s_dp_last_abort & 0x1FU) == 0x1FU);
    arm_memap_dmi_stats_t st;
    arm_memap_dmi_get_stats(&st);
    assert(!st.tar_valid);
    debug_transport_release();
    printf("  [PASS] test_sbadata0_burst\n");
}

static void test_sbadata0_full_packet_burst(void)
{
    static _Alignas(4) uint8_t wr_aligned[1000U * 4U];
    static _Alignas(4) uint8_t rd_aligned[1000U * 4U];
    static uint8_t wr_unaligned_raw[600U * 4U + 1U];
    static uint8_t rd_unaligned_raw[600U * 4U + 1U];
    const uint32_t sizes[] = { 512U, 1000U };

    reset_mock_state();
    s_board.arm_mem_burst_all_rates = true;
    debug_transport_init();
    assert(debug_transport_configure(DEBUG_TRANSPORT_ARM_MEMAP_DMI, 20000000U) == PROBER_STATUS_OK);
    assert(riscv_debug_get_info(NULL) == PROBER_STATUS_OK);

    /* Aligned 512-word and 1000-word full-packet bursts (crosses old 64-word cap). */
    for (unsigned s = 0U; s < sizeof(sizes) / sizeof(sizes[0]); ++s) {
        const uint32_t words = sizes[s];
        for (uint32_t i = 0U; i < words; ++i) {
            probex_store_le32(wr_aligned + i * 4U, (0x5A000000U ^ (words << 12)) + i);
        }

        s_swd_tar_writes = 0U;
        s_swd_burst_calls = 0U;
        s_swd_burst_words = 0U;
        s_dm_sbdata0_writes = 0U;
        s_dm_sbcs_reads = 0U;
        assert(riscv_debug_write_memory_sba(0x20000000U, 4U, wr_aligned, words * 4U) == PROBER_STATUS_OK);
        assert(s_dm_sbdata0_writes == words);
        assert(s_swd_burst_calls == 1U); /* single full-packet SWD burst */
        assert(s_swd_burst_words == words);
        /* First call quiesces sbaccess 0->2 (6 reads); steady state is 4 reads. */
        assert(s_dm_sbcs_reads == (s == 0U ? 6U : 4U));
        for (uint32_t i = 0U; i < words; ++i) {
            assert(s_sba_mem[i] == ((0x5A000000U ^ (words << 12)) + i));
        }

        memset(rd_aligned, 0, words * 4U);
        s_swd_burst_calls = 0U;
        s_swd_burst_words = 0U;
        s_dm_sbdata0_reads = 0U;
        s_dm_sbcs_reads = 0U;
        assert(riscv_debug_read_memory_sba(0x20000000U, 4U, rd_aligned, words * 4U) == PROBER_STATUS_OK);
        assert(s_dm_sbdata0_reads == words);
        assert(s_swd_burst_calls == 2U); /* 1 prime + 1 single (words - 2) full-packet burst */
        assert(s_swd_burst_words == words - 1U); /* final word read via scalar SBDATA0 */
        assert(s_dm_sbcs_reads == 4U); /* pre-ready + cfg-verify + post-ready + disable-verify (was 5) */
        assert(memcmp(wr_aligned, rd_aligned, words * 4U) == 0);
    }

    /* Unaligned 600-word transfer stages in 256-word chunks: 256 + 256 + 88 = 3 write bursts. */
    uint8_t *wr_u = wr_unaligned_raw + 1U;
    uint8_t *rd_u = rd_unaligned_raw + 1U;
    for (uint32_t i = 0U; i < 600U; ++i) {
        probex_store_le32(wr_u + i * 4U, 0xC3C30000U | i);
    }
    s_swd_burst_calls = 0U;
    s_dm_sbdata0_writes = 0U;
    assert(riscv_debug_write_memory_sba(0x20000000U, 4U, wr_u, 600U * 4U) == PROBER_STATUS_OK);
    assert(s_dm_sbdata0_writes == 600U);
    assert(s_swd_burst_calls == 3U);

    memset(rd_u, 0, 600U * 4U);
    s_swd_burst_calls = 0U;
    s_dm_sbdata0_reads = 0U;
    assert(riscv_debug_read_memory_sba(0x20000000U, 4U, rd_u, 600U * 4U) == PROBER_STATUS_OK);
    assert(s_dm_sbdata0_reads == 600U);
    assert(s_swd_burst_calls == 4U); /* 1 prime + 256 + 256 + 87 */
    assert(memcmp(wr_u, rd_u, 600U * 4U) == 0);

    /* Non-all-rate boards remain safely capped at 64 words per SWD burst. */
    s_board.arm_mem_burst_all_rates = false;
    s_swd_burst_calls = 0U;
    s_dm_sbdata0_writes = 0U;
    assert(riscv_debug_write_memory_sba(0x20000000U, 4U, wr_aligned, 128U * 4U) == PROBER_STATUS_OK);
    assert(s_dm_sbdata0_writes == 128U);
    assert(s_swd_burst_calls == 2U); /* 2 x 64 words */
    s_board.arm_mem_burst_all_rates = true;

    /* SBA error during burst read is preserved (not masked by W1C disable). */
    s_dm_sbdata0_reads = 0U;
    s_inject_sba_error_after_reads = 2U;
    s_inject_sba_error_code = 3U; /* sberror=3 -> PROBER_STATUS_INVALID_ARGUMENT */
    assert(riscv_debug_read_memory_sba(0x20000000U, 4U, rd_aligned, 16U) == PROBER_STATUS_INVALID_ARGUMENT);
    s_inject_sba_error_after_reads = 0U;
    s_inject_sba_error_code = 0U;
    assert((s_sba_sbcs & SBCS_SBERROR_MASK) == 0U); /* cleared by streaming disable */
    assert(riscv_debug_read_memory_sba(0x20000000U, 4U, rd_aligned, 16U) == PROBER_STATUS_OK);

    debug_transport_release();
    printf("  [PASS] test_sbadata0_full_packet_burst\n");
}

static void test_under_reset_setresethaltreq(void)
{
    reset_mock_state();
    s_dmstat_poll_countdown = 2U; /* running for 2 polls, then allhalted */
    debug_transport_init();
    assert(debug_transport_configure(DEBUG_TRANSPORT_ARM_MEMAP_DMI, 20000000U) == PROBER_STATUS_OK);

    /* 1) Explicit connect-under-reset single-shot helper sequence. */
    s_event_count = 0U;
    uint32_t dmstatus = 0U;
    assert(arm_memap_dmi_connect_under_reset(10000U, &dmstatus) == PROBER_STATUS_OK);
    assert((dmstatus & DMSTATUS_ALLHALTED) != 0U);
    assert(s_nrst_assert_count == 1U);
    assert(!s_reset_low);
    assert(s_last_delay_us >= 1000U);

    /* Verify exact order: nRESET low -> power_up -> DMCONTROL 0x1 -> 0x9 -> nRESET high -> delay 10ms -> 0x5 -> DMSTATUS poll */
    unsigned i = 0U;
    assert(s_events[i].kind == EV_NRST_LOW); ++i;
    assert(s_events[i].kind == EV_PWRUP); ++i;
    assert(s_events[i].kind == EV_DMCTL_WRITE && s_events[i].val == 0x00000001U); ++i;
    assert(s_events[i].kind == EV_DMCTL_WRITE && s_events[i].val == 0x00000009U); ++i;
    assert(s_events[i].kind == EV_NRST_HIGH); ++i;
    assert(s_events[i].kind == EV_DELAY && s_events[i].val == 10000U); ++i;
    assert(s_events[i].kind == EV_DMCTL_WRITE && s_events[i].val == 0x00000005U); ++i;
    assert(s_events[i].kind == EV_DMSTAT_READ);

    /* 2) Explicit system reset-and-halt (ndm_assert, hart_reset=false) uses physical nRESET (method 5). */
    s_event_count = 0U;
    s_dmstat_poll_countdown = 1U;
    riscv_ndm_reset_t rst = {0};
    riscv_hart_status_t hart = {0};
    assert(riscv_debug_ndm_assert(&rst, true) == PROBER_STATUS_OK);
    assert(rst.method == 5U && s_reset_low && s_nrst_assert_count == 2U);
    assert(riscv_debug_ndm_deassert(&rst) == PROBER_STATUS_OK);
    assert(!s_reset_low);
    assert(riscv_debug_ndm_observe(&rst, &hart) == PROBER_STATUS_BUSY);
    assert(riscv_debug_ndm_observe(&rst, &hart) == PROBER_STATUS_OK);
    assert((hart.dmstatus & DMSTATUS_ALLHALTED) != 0U && rst.attempted == 0U);
    debug_transport_release();
    printf("  [PASS] test_under_reset_setresethaltreq\n");
}

static void assert_all_dmcontrol_writes_select_hart(uint32_t expected_hart)
{
    unsigned dmctl_writes = 0U;
    for (unsigned idx = 0U; idx < s_event_count; ++idx) {
        if (s_events[idx].kind == EV_DMCTL_WRITE) {
            const uint32_t val = s_events[idx].val;
            assert(((val >> 16U) & 0x3FFU) == expected_hart);
            assert((val & (DMCONTROL_NDMRESET | DMCONTROL_SETRESETHALTREQ | DMCONTROL_CLRRESETHALTREQ)) == 0U);
            ++dmctl_writes;
        }
    }
    assert(dmctl_writes >= 2U);
}

static void test_per_hart_reset_direct_hart1(void)
{
    riscv_hart_status_t hart = {0};

    reset_mock_state();
    s_mock_multi_hart = true;
    s_mock_hartreset_supported = true;
    s_mock_ndmreset_supported = true;
    s_hart_halted[0] = false;
    s_hart_halted[1] = false;

    debug_transport_init();
    assert(debug_transport_configure(DEBUG_TRANSPORT_ARM_MEMAP_DMI, 20000000U) == PROBER_STATUS_OK);
    assert(riscv_debug_get_info(NULL) == PROBER_STATUS_OK);
    assert(riscv_debug_select_hart(1U, &hart) == PROBER_STATUS_OK);
    assert(hart.hart_index == 1U && (hart.flags & RISCV_HART_STATUS_RUNNING) != 0U);

    s_event_count = 0U;
    s_nrst_assert_count = 0U;
    memset(&hart, 0, sizeof(hart));
    assert(riscv_debug_reset_hart(true, &hart) == PROBER_STATUS_OK);

    /* Hart 1 halted and reported; hart 0 untouched; physical nRESET never asserted. */
    assert(hart.hart_index == 1U);
    assert((hart.flags & RISCV_HART_STATUS_HALTED) != 0U);
    assert(g_rd_debug.info.selected_hart == 1U);
    assert(s_hart_halted[1] && !s_hart_havereset[1]); /* acknowledged on cleanup */
    assert(!s_hart_halted[0] && !s_hart_havereset[0]);
    assert(s_nrst_assert_count == 0U && !s_reset_low);
    assert_all_dmcontrol_writes_select_hart(1U);

    debug_transport_release();
    printf("  [PASS] test_per_hart_reset_direct_hart1\n");
}

static void test_per_hart_reset_segmented_hart1(void)
{
    riscv_ndm_reset_t rst = {0};
    riscv_hart_status_t hart = {0};

    reset_mock_state();
    s_mock_multi_hart = true;
    s_mock_hartreset_supported = true;
    s_mock_ndmreset_supported = true;
    s_hart_halted[0] = false;
    s_hart_halted[1] = false;

    debug_transport_init();
    assert(debug_transport_configure(DEBUG_TRANSPORT_ARM_MEMAP_DMI, 20000000U) == PROBER_STATUS_OK);
    assert(riscv_debug_get_info(NULL) == PROBER_STATUS_OK);
    assert(riscv_debug_select_hart(1U, &hart) == PROBER_STATUS_OK);
    assert(hart.hart_index == 1U && (hart.flags & RISCV_HART_STATUS_RUNNING) != 0U);

    s_event_count = 0U;
    s_nrst_assert_count = 0U;
    memset(&hart, 0, sizeof(hart));

    assert(riscv_debug_hart_reset_assert(&rst, true) == PROBER_STATUS_OK);
    assert(rst.method == 1U);
    assert(rst.hart_index == 1U);
    assert(rst.dmcontrol_base == (DMCONTROL_DMACTIVE | (1UL << 16U)));
    assert(s_nrst_assert_count == 0U && !s_reset_low);

    assert(riscv_debug_ndm_deassert(&rst) == PROBER_STATUS_OK);
    assert(s_nrst_assert_count == 0U && !s_reset_low);

    assert(riscv_debug_ndm_observe(&rst, &hart) == PROBER_STATUS_OK);
    assert(hart.hart_index == 1U);
    assert((hart.flags & RISCV_HART_STATUS_HALTED) != 0U);
    assert(rst.attempted == 0U);
    assert(riscv_debug_ndm_cleanup(&rst) == PROBER_STATUS_OK);

    /* Hart 1 halted and reported; hart 0 untouched; physical nRESET never asserted. */
    assert(s_hart_halted[1] && !s_hart_havereset[1]);
    assert(!s_hart_halted[0] && !s_hart_havereset[0]);
    assert(s_nrst_assert_count == 0U && !s_reset_low);
    assert_all_dmcontrol_writes_select_hart(1U);

    debug_transport_release();
    printf("  [PASS] test_per_hart_reset_segmented_hart1\n");
}

static void test_per_hart_reset_unsupported_no_physical_reset(void)
{
    riscv_ndm_reset_t rst = {0};
    riscv_hart_status_t hart = {0};

    reset_mock_state();
    s_mock_multi_hart = true;
    s_mock_hartreset_supported = false;
    s_mock_ndmreset_supported = false;
    s_hart_halted[0] = false;
    s_hart_halted[1] = false;

    debug_transport_init();
    assert(debug_transport_configure(DEBUG_TRANSPORT_ARM_MEMAP_DMI, 20000000U) == PROBER_STATUS_OK);
    assert(riscv_debug_get_info(NULL) == PROBER_STATUS_OK);
    assert(riscv_debug_select_hart(1U, &hart) == PROBER_STATUS_OK);

    /* 1) Direct per-hart reset reports UNAVAILABLE without asserting nRESET or halting either hart. */
    s_event_count = 0U;
    s_nrst_assert_count = 0U;
    memset(&hart, 0, sizeof(hart));
    assert(riscv_debug_reset_hart(true, &hart) == PROBER_STATUS_UNAVAILABLE);
    assert(hart.hart_index == 1U && g_rd_debug.info.selected_hart == 1U);
    assert(!s_hart_halted[0] && !s_hart_halted[1]);
    assert(s_nrst_assert_count == 0U && !s_reset_low);

    /* 2) Direct per-hart reset still refuses board-wide reset even if DMCONTROL.ndmreset exists. */
    s_mock_ndmreset_supported = true;
    s_event_count = 0U;
    s_nrst_assert_count = 0U;
    assert(riscv_debug_reset_hart(true, &hart) == PROBER_STATUS_UNAVAILABLE);
    assert(!s_hart_halted[0] && !s_hart_halted[1]);
    assert(!s_hart_havereset[0] && !s_hart_havereset[1]);
    assert(s_nrst_assert_count == 0U && !s_reset_low);

    /* 3) Segmented per-hart reset with unsupported hartreset/ndmreset reports UNAVAILABLE without nRESET. */
    s_mock_ndmreset_supported = false;
    s_event_count = 0U;
    s_nrst_assert_count = 0U;
    memset(&rst, 0, sizeof(rst));
    assert(riscv_debug_hart_reset_assert(&rst, true) == PROBER_STATUS_UNAVAILABLE);
    assert(rst.hart_index == 1U);
    assert(riscv_debug_ndm_cleanup(&rst) == PROBER_STATUS_OK);
    assert(!s_hart_halted[0] && !s_hart_halted[1]);
    assert(s_nrst_assert_count == 0U && !s_reset_low);

    debug_transport_release();
    printf("  [PASS] test_per_hart_reset_unsupported_no_physical_reset\n");
}

static void test_dcsr_progbuf_fallback(void)
{
    uint64_t val = 0U;
    reset_mock_state();
    s_dcsr_reject_abstract = true; /* AG32 DM 0.13: abstract dcsr returns cmderr=2 */
    debug_transport_init();
    assert(debug_transport_configure(DEBUG_TRANSPORT_ARM_MEMAP_DMI, 20000000U) == PROBER_STATUS_OK);
    assert(riscv_debug_get_info(NULL) == PROBER_STATUS_OK);
    assert(g_rd_debug.info.progbufsize == 16U && g_rd_debug.info.datacount == 1U);

    assert(riscv_debug_read_register(CSR_DCSR, 4U, &val) == PROBER_STATUS_OK);
    assert(val == 0x40000003U);
    assert(s_progbuf_exec_count == 1U);
    assert(s_s0_val == 0xCAFEBABEU); /* s0 preserved */

    assert(riscv_debug_write_register(CSR_DCSR, 4U, 0x40000007U) == PROBER_STATUS_OK);
    assert(s_dcsr_val == 0x40000007U);
    assert(s_progbuf_exec_count == 2U);
    assert(s_s0_val == 0xCAFEBABEU); /* s0 preserved */

    debug_transport_release();
    printf("  [PASS] test_dcsr_progbuf_fallback\n");
}

static void test_fence_i_misa_progbuf_fallback(void)
{
    reset_mock_state();
    s_all_csr_reject_abstract = true; /* AG32: all CSRs reject abstract cmderr=2 */
    debug_transport_init();
    assert(debug_transport_configure(DEBUG_TRANSPORT_ARM_MEMAP_DMI, 20000000U) == PROBER_STATUS_OK);
    assert(riscv_debug_get_info(NULL) == PROBER_STATUS_OK);
    assert(riscv_debug_select_hart(0U, NULL) == PROBER_STATUS_OK);
    s_dm_regs[DMI_DM_DMCONTROL] = DMCONTROL_DMACTIVE;
    s_dm_regs[DMI_DM_DATA0] = 0x11223344U;
    s_dm_regs[DMI_DM_PROGBUF0] = 0xDEADBEEFU;
    s_dm_regs[DMI_DM_PROGBUF0 + 1U] = 0xFEEDFACEU;
    s_s0_val = 0xCAFEBABEU;
    s_abstract_cmderr = 0U;

    riscv_debug_fence_result_t res;
    assert(riscv_debug_fence_i(4U, &res) == PROBER_STATUS_OK);
    assert(res.primary_status == PROBER_STATUS_OK);
    assert(res.cleanup_status == PROBER_STATUS_OK);
    assert((res.flags & RISCV_DEBUG_FENCE_SUBMISSION_ATTEMPTED) != 0U);
    assert((res.flags & RISCV_DEBUG_FENCE_COMPLETED) != 0U);
    assert((res.flags & RISCV_DEBUG_FENCE_CONTEXT_RESTORED) != 0U);
    assert(s_fence_i_exec_count == 1U);
    assert(s_s0_val == 0xCAFEBABEU);
    assert(s_dm_regs[DMI_DM_DATA0] == 0x11223344U);
    assert(s_dm_regs[DMI_DM_PROGBUF0] == 0xDEADBEEFU);
    assert(s_dm_regs[DMI_DM_PROGBUF0 + 1U] == 0xFEEDFACEU);
    assert(s_abstract_cmderr == 0U);

    debug_transport_release();
    printf("  [PASS] test_fence_i_misa_progbuf_fallback\n");
}

static void test_get_trigger_optional_tdata3(void)
{
    riscv_trigger_info_t trig;

    /* Case A: TDATA3 throws illegal instruction (cmderr=3) via progbuf */
    reset_mock_state();
    s_all_csr_reject_abstract = true;
    s_tdata3_progbuf_cmderr = 3U;
    debug_transport_init();
    assert(debug_transport_configure(DEBUG_TRANSPORT_ARM_MEMAP_DMI, 20000000U) == PROBER_STATUS_OK);
    assert(riscv_debug_get_info(NULL) == PROBER_STATUS_OK);

    assert(riscv_debug_get_trigger(0U, 4U, &trig) == PROBER_STATUS_OK);
    assert(trig.tdata1 == s_tdata1_val);
    assert(trig.tdata2 == s_tdata2_val);
    assert(trig.tdata3 == 0U);
    assert(s_abstract_cmderr == 0U);
    assert(s_s0_val == 0xCAFEBABEU);

    /* clear_trigger also tolerates missing optional TDATA3 */
    assert(riscv_debug_clear_trigger(0U, 4U) == PROBER_STATUS_OK);
    assert(s_tdata1_val == 0U && s_tdata2_val == 0U);
    assert(s_abstract_cmderr == 0U);

    /* Case B: TDATA3 reports unsupported (cmderr=2) */
    s_tdata1_val = 0x28001041U;
    s_tdata2_val = 0x80005678U;
    s_tdata3_progbuf_cmderr = 2U;
    assert(riscv_debug_get_trigger(0U, 4U, &trig) == PROBER_STATUS_OK);
    assert(trig.tdata1 == 0x28001041U);
    assert(trig.tdata2 == 0x80005678U);
    assert(trig.tdata3 == 0U);
    assert(s_abstract_cmderr == 0U);
    assert(s_s0_val == 0xCAFEBABEU);

    debug_transport_release();
    printf("  [PASS] test_get_trigger_optional_tdata3\n");
}

static void test_trigger_progbuf_ag32_probe_and_flash_bp(void)
{
    uint16_t count = 0U;
    uint16_t mask = 0U;
    riscv_trigger_info_t trig;

    /* AG32 profile: all CSR abstract accesses return cmderr=2; progbuf
     * tinfo (0x7A4) and tdata3 (0x7A3) raise illegal instruction (cmderr=3). */
    reset_mock_state();
    s_all_csr_reject_abstract = true;
    s_tinfo_progbuf_cmderr = 3U;
    s_tdata3_progbuf_cmderr = 3U;
    s_tselect_max = 4U;
    s_tdata1_val = 0x20000000U; /* type=2 (mcontrol), disabled */
    s_tdata2_val = 0U;
    s_tdata1_keep_type2 = true;
    debug_transport_init();
    assert(debug_transport_configure(DEBUG_TRANSPORT_ARM_MEMAP_DMI, 20000000U) == PROBER_STATUS_OK);
    assert(riscv_debug_get_info(NULL) == PROBER_STATUS_OK);

    /* 1) Enumerate triggers falls back from missing tinfo to tdata1.type=2. */
    assert(riscv_debug_enumerate_triggers(4U, &count, &mask) == PROBER_STATUS_OK);
    assert(count == 4U);
    assert(mask == (1U << TRIGGER_TYPE_MCONTROL));
    assert(s_abstract_cmderr == 0U);
    assert(s_s0_val == 0xCAFEBABEU);

    /* 2) Get trigger reads tdata1/tdata2 via progbuf and treats missing tdata3 as 0. */
    assert(riscv_debug_get_trigger(0U, 4U, &trig) == PROBER_STATUS_OK);
    assert(trig.type == TRIGGER_TYPE_MCONTROL);
    assert(trig.tdata1 == 0x20000000U);
    assert(trig.tdata2 == 0U);
    assert(trig.tdata3 == 0U);
    assert(s_abstract_cmderr == 0U);
    assert(s_s0_val == 0xCAFEBABEU);

    /* 3) Configure Flash execute HW breakpoint at 0x80000000 (M-mode, action=debug). */
    memset(&trig, 0, sizeof(trig));
    assert(riscv_debug_configure_trigger(0U, 4U, RISCV_TRIGGER_KIND_EXECUTE,
                                         RISCV_TRIGGER_MODE_M, 0U, 0x80000000U,
                                         &trig) == PROBER_STATUS_OK);
    assert(trig.type == TRIGGER_TYPE_MCONTROL);
    assert(trig.kind == RISCV_TRIGGER_KIND_EXECUTE);
    assert(trig.mode_mask == RISCV_TRIGGER_MODE_M);
    assert(trig.tdata2 == 0x80000000U);
    assert(trig.tdata3 == 0U);
    assert((trig.tdata1 & (1ULL << 27)) != 0U); /* dmode=1 */
    assert(((trig.tdata1 >> 12) & 0xFU) == TRIGGER_ACTION_DEBUG);
    assert(s_abstract_cmderr == 0U);
    assert(s_s0_val == 0xCAFEBABEU);

    /* 4) Clear trigger succeeds via progbuf even with tdata3 absent. */
    assert(riscv_debug_clear_trigger(0U, 4U) == PROBER_STATUS_OK);
    assert(s_tdata1_val == 0x20000000U);
    assert(s_tdata2_val == 0U);
    assert(s_abstract_cmderr == 0U);
    assert(s_s0_val == 0xCAFEBABEU);

    /* 5) WARL read-as-zero tinfo also falls back cleanly to tdata1. */
    s_tinfo_progbuf_cmderr = 0U;
    s_tinfo_val = 0U;
    count = 0U;
    mask = 0U;
    assert(riscv_debug_enumerate_triggers(4U, &count, &mask) == PROBER_STATUS_OK);
    assert(count == 4U && mask == (1U << TRIGGER_TYPE_MCONTROL));

    /* 6) cmderr=2 on progbuf tinfo also falls back cleanly. */
    s_tinfo_progbuf_cmderr = 2U;
    count = 0U;
    mask = 0U;
    assert(riscv_debug_enumerate_triggers(4U, &count, &mask) == PROBER_STATUS_OK);
    assert(count == 4U && mask == (1U << TRIGGER_TYPE_MCONTROL));

    debug_transport_release();
    printf("  [PASS] test_trigger_progbuf_ag32_probe_and_flash_bp\n");
}

static void test_trigger_tinfo_fatal_error_propagates(void)
{
    uint16_t count = 0U;
    uint16_t mask = 0U;

    reset_mock_state();
    s_all_csr_reject_abstract = true;
    s_tinfo_progbuf_cmderr = 5U; /* non-optional command error (e.g. bus/other fault) */
    s_tselect_max = 4U;
    s_tdata1_val = 0x20000000U;
    debug_transport_init();
    assert(debug_transport_configure(DEBUG_TRANSPORT_ARM_MEMAP_DMI, 20000000U) == PROBER_STATUS_OK);
    assert(riscv_debug_get_info(NULL) == PROBER_STATUS_OK);

    assert(riscv_debug_enumerate_triggers(4U, &count, &mask) == PROBER_STATUS_IO_FAULT);
    debug_transport_release();
    printf("  [PASS] test_trigger_tinfo_fatal_error_propagates\n");
}

int main(void)
{
    printf("Running ARM_MEMAP_DMI offline unit tests...\n");
    test_enum_debug_transports();
    {
        probex_session_t session = { .hello_complete = true, .host_max_rx_body = 512U };
        const uint8_t dest[] = { 3, 0 };
        tunnel_frame_t req = { .tunnel_id = PROBER_TUNNEL_CONTROL, .opcode = 10, .body_length = 1, .body = dest };
        tunnel_reply_t reply = {0};
        active_stream = true;
        assert(tunnel_control_handle(&session, &req, &reply) == PROBER_STATUS_BUSY);
        assert(session.reboot_after_response == PROBEX_BOOTLOADER_NONE);
        active_stream = false;
        req.body_length = 2;
        assert(tunnel_control_handle(&session, &req, &reply) == PROBER_STATUS_LENGTH_MISMATCH);
        assert(session.reboot_after_response == PROBEX_BOOTLOADER_NONE);
        req.body_length = 1;
        assert(tunnel_control_handle(&session, &req, &reply) == PROBER_STATUS_OK);
        assert(session.reboot_after_response == PROBEX_BOOTLOADER_WCH_IAP);
    }
    test_tar_cache_and_generic_dpidr();
    test_sbadata0_burst();
    test_sbadata0_full_packet_burst();
    test_under_reset_setresethaltreq();
    test_per_hart_reset_direct_hart1();
    test_per_hart_reset_segmented_hart1();
    test_per_hart_reset_unsupported_no_physical_reset();
    test_dcsr_progbuf_fallback();
    test_fence_i_misa_progbuf_fallback();
    test_get_trigger_optional_tdata3();
    test_trigger_progbuf_ag32_probe_and_flash_bp();
    test_trigger_tinfo_fatal_error_propagates();
    printf("ALL ARM_MEMAP_DMI tests PASSED (13/13 suites).\n");
    return 0;
}
