/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef PROBEX_CH32V30X_SYSTEM_H
#define PROBEX_CH32V30X_SYSTEM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

extern uint32_t SystemCoreClock;

void SystemInit(void);
void SystemCoreClockUpdate(void);

#ifdef __cplusplus
}
#endif

#endif /* PROBEX_CH32V30X_SYSTEM_H */
