// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <stdint.h>
#include <stdbool.h>

enum { AKALINK_SECTOR_SIZE = 4096, AKALINK_PAGE_SIZE = 256 };
bool akalink_erase_sector(uint32_t address);
bool akalink_program(uint32_t address, const void *data, uint32_t length);
