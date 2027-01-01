/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once
#include <stdint.h>
#define FLASH_COMPLETE 0
#define FLASH_FLAG_EOP 1
#define FLASH_FLAG_WRPRTERR 2
#define FLASH_ClearFlag(flags) ((void)(flags))
#define FLASH_Unlock() ((void)0)
#define FLASH_Lock() ((void)0)
int FLASH_ErasePage(uintptr_t addr);
int FLASH_ROM_WRITE(uintptr_t addr, uint32_t *src, unsigned bytes);
int FLASH_ProgramWord(uintptr_t addr, uint32_t word);
