/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once
#include <stdint.h>
#define PAGE_SIZE 4096U
extern uint8_t flash[224 * 1024];
#define APP_BASE ((uintptr_t)flash + 8192)
#define META_BASE ((uintptr_t)flash + sizeof flash - PAGE_SIZE)
#define APP_END (META_BASE - EXTRA)
#define APP_SIZE (APP_END - APP_BASE)
