/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once
#include <stdbool.h>
bool platform_init(void);
bool platform_has_hse(void);
bool uart_tx_quiet(void);
void uart_tx_resume(void);
void cdc_uart_set_enabled(bool enable);
void log_text(const char *text);

#include <stdint.h>
// RM RAM_CODE_MOD = 01x, independent of the SDK's truncated two-bit mask.
static inline bool layout_matches(uint32_t chip, uint32_t obr)
{
#ifdef PROBEX_BOARD_WCHLINKE
    return (chip >> 20) == 0x305U && !(obr & 1U);
#else
    uint32_t mode = (obr >> 7) & 7;
    return (chip >> 16) == 0x3173 && (mode == 2 || mode == 3) && !(obr & 3);
#endif
}
