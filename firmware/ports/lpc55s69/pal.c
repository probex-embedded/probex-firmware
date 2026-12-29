// SPDX-License-Identifier: BSD-3-Clause
#include "probex_pal.h"
#include "clock_config.h"
#include "fsl_clock.h"
#include "fsl_iap_ffr.h"
#include "fsl_power.h"
#include "fsl_reset.h"
#include "fsl_wwdt.h"
#include <string.h>

static uint32_t uid[4];
static bool uid_valid;
static volatile struct {
    uint32_t magic, cause, pc, value;
} fault __attribute__((section(".noinit.$rpmsg_sh_mem.fault")));

#define FAULT_MAGIC 0x50584654U

void lpc55_init(void)
{
    /* PA6 and LPCXpresso55S69 use the same 16 MHz crystal. */
    BOARD_BootClockPLL100M();
    flash_config_t flash = {0};
    uid_valid = FLASH_Init(&flash) == kStatus_Success && FFR_Init(&flash) == kStatus_Success &&
                FFR_GetUUID(&flash, (uint8_t *)uid) == kStatus_Success;
    /* The loader uses ROM IAP throughout its lifetime. Erase and program
     * require a system clock at or below 100 MHz (MCUXpresso fsl_iap.c). */
#ifndef PA6_LOADER
    /* Only the application on revision 1B uses the 150 MHz scan profile. */
    if (Chip_GetVersion() == 1U) BOARD_BootClockPLL150M();
#endif
    /* MAIN_CLK = AHB. One free-running counter, independent of
     * either core's optional debug/trace hardware. No MAT pin is muxed. */
    CLOCK_AttachClk(kMAIN_CLK_to_CTIMER0);
    CLOCK_EnableClock(kCLOCK_Timer0);
    RESET_PeripheralReset(kCTIMER0_RST_SHIFT_RSTn);
    CTIMER0->PR = 0;
    CTIMER0->TCR = CTIMER_TCR_CEN_MASK;
}

size_t probex_pal_read_uid_words(uint32_t *words, size_t capacity)
{
    if (!uid_valid || !words) return 0;
    size_t count = capacity < 4 ? capacity : 4;
    memcpy(words, uid, count * sizeof(*words));
    return count;
}

uint32_t probex_pal_cycles_hz(void) { return SystemCoreClock; }
uint32_t probex_pal_timer_hz(void) { return SystemCoreClock; }

/* Each core extends the same timer locally. PRIMASK protects only this CPU.
 * Both cores report progress within 8 s, well before the counter wraps. */
uint64_t probex_pal_cycles_now(void)
{
    static uint64_t extended[2];
    uint64_t *local = &extended[SCB->VTOR == (uintptr_t)pa6_cpu1_vectors];
    uint32_t state = probex_pal_irq_lock();
    *local += (uint32_t)(probex_pal_cycles32_now() - (uint32_t)*local);
    uint64_t now = *local;
    probex_pal_irq_unlock(state);
    return now;
}

uint64_t probex_pal_timer_ticks(void) { return probex_pal_cycles_now(); }

void probex_pal_delay_us(uint32_t us)
{
    uint64_t start = probex_pal_cycles_now();
    uint64_t ticks = (uint64_t)us * (SystemCoreClock / 1000000U);
    while (probex_pal_cycles_now() - start < ticks) {}
}

uint32_t probex_pal_take_reset_flags(void)
{
    power_device_reset_cause_t cause;
    power_device_boot_mode_t mode;
    uint32_t wake;
    POWER_GetWakeUpCause(&cause, &mode, &wake);
    switch (cause) {
    case kRESET_CAUSE_POR: return PROBEX_RESET_REASON_POWER_ON;
    case kRESET_CAUSE_PADRESET: return PROBEX_RESET_REASON_PIN;
    case kRESET_CAUSE_BODRESET: return PROBEX_RESET_REASON_BROWNOUT;
    case kRESET_CAUSE_CDOGRESET:
    case kRESET_CAUSE_WDTRESET: return PROBEX_RESET_REASON_WATCHDOG;
    case kRESET_CAUSE_ARMSYSTEMRESET:
    case kRESET_CAUSE_SWRRESET: return PROBEX_RESET_REASON_SOFTWARE;
    default: return 0;
    }
}

void probex_pal_fault_write(uint32_t cause, uint32_t pc, uint32_t value)
{
    fault.magic = 0;
    fault.cause = cause;
    fault.pc = pc;
    fault.value = value;
    fault.magic = FAULT_MAGIC;
}

bool probex_pal_fault_read(uint32_t *cause, uint32_t *pc, uint32_t *value, bool clear)
{
    if (fault.magic != FAULT_MAGIC) return false;
    if (cause) *cause = fault.cause;
    if (pc) *pc = fault.pc;
    if (value) *value = fault.value;
    if (clear) fault.magic = 0;
    return true;
}

_Noreturn void probex_pal_fatal_reset(uint32_t cause, uint32_t pc, uint32_t value)
{
    probex_pal_fault_write(cause, pc, value);
    NVIC_SystemReset();
}

void probex_pal_watchdog_start(void)
{
    POWER_DisablePD(kPDRUNCFG_PD_FRO1M);
    SYSCON->CLOCK_CTRL |= SYSCON_CLOCK_CTRL_FRO1MHZ_CLK_ENA_MASK;
    CLOCK_SetClkDiv(kCLOCK_DivWdtClk, 1, false);
    wwdt_config_t config;
    WWDT_GetDefaultConfig(&config);
    config.enableWatchdogReset = true;
    config.clockFreq_Hz = CLOCK_GetWdtClkFreq();
    config.timeoutValue = 8U * (config.clockFreq_Hz / 4U);
    WWDT_Init(WWDT, &config);
}

void probex_pal_watchdog_kick(void)
{
    (void)probex_pal_cycles_now();
    WWDT_Refresh(WWDT);
}

void probex_pal_usb_hw_init(uint8_t busid, uintptr_t *reg_base)
{
    (void)busid;
    POWER_DisablePD(kPDRUNCFG_PD_USB1_PHY);
    RESET_PeripheralReset(kUSB1H_RST_SHIFT_RSTn);
    RESET_PeripheralReset(kUSB1D_RST_SHIFT_RSTn);
    RESET_PeripheralReset(kUSB1_RST_SHIFT_RSTn);
    RESET_PeripheralReset(kUSB1RAM_RST_SHIFT_RSTn);
    CLOCK_EnableClock(kCLOCK_Usbh1);
    USBHSH->PORTMODE = USBHSH_PORTMODE_SW_PDCOM_MASK;
    USBHSH->PORTMODE |= USBHSH_PORTMODE_DEV_ENABLE_MASK;
    CLOCK_DisableClock(kCLOCK_Usbh1);
    if (!CLOCK_EnableUsbhs0PhyPllClock(kCLOCK_UsbPhySrcExt, 16000000U) ||
        !CLOCK_EnableUsbhs0DeviceClock(kCLOCK_UsbSrcUnused, 0U))
        probex_pal_fatal_reset(0x55534231U, 0, 0);
    CLOCK_EnableClock(kCLOCK_UsbRam1);
    USBPHY->CTRL_SET = USBPHY_CTRL_SET_ENUTMILEVEL2_MASK | USBPHY_CTRL_SET_ENUTMILEVEL3_MASK |
                       USBPHY_CTRL_SET_ENAUTOCLR_CLKGATE_MASK | USBPHY_CTRL_SET_ENAUTOCLR_PHY_PWD_MASK;
    USBPHY->PWD = 0;
    /* SDK 2.16 returns success for a supported divisor, before checking
     * LOCK. Do not assert the controller's soft-connect until PHY is ready. */
    const uint32_t start = probex_pal_cycles32_now();
    while (!(USBPHY->PLL_SIC & USBPHY_PLL_SIC_PLL_LOCK_MASK)) {
        if (probex_pal_cycles32_now() - start >= SystemCoreClock / 20U)
            probex_pal_fatal_reset(0x55534232U, 0, USBPHY->PLL_SIC);
    }
    *reg_base = USBHSD_BASE;
}
