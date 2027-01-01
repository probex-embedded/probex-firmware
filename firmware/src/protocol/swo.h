/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once
#include "probex_protocol.h"
#include <string.h>

enum { SWO_CAPS, SWO_START, SWO_READ, SWO_STATUS, SWO_STOP, SWO_RELEASE, SWO_RATES };
#ifndef PROBEX_SWO_MAX_BAUD
#define PROBEX_SWO_MAX_BAUD 8000000U
#elif PROBEX_SWO_MAX_BAUD != 8000000 && PROBEX_SWO_MAX_BAUD != 10000000
#error "Unsupported SWO rate profile"
#endif
enum { SWO_HEADER=24, SWO_MAX_CHUNK=4096, SWO_MIN_BAUD=10000, SWO_CONTINUOUS_MAX=8000000,
       SWO_MAX_BAUD=PROBEX_SWO_MAX_BAUD };
enum { SWO_CAPS_RATES=0x80, SWO_RATES_HEADER=16, SWO_ENCODING_NRZ=1 };
enum { SWO_GAP=1, SWO_FRAMING=2, SWO_DMA_ERROR=4 };
typedef struct {
    uint32_t id, baud, first, end;
    uint8_t state, flags;
} swo_capture_t;

static inline uint32_t swo_copy(const uint8_t *ring, uint32_t size, uint32_t from,
                                uint32_t count, uint8_t *dst, uint32_t limit)
{
    uint32_t n = count < limit ? count : limit;
    const uint32_t offset = from & (size-1U);
    const uint32_t head = n < size-offset ? n : size-offset;
    __builtin_memcpy(dst, ring+offset, head);
    __builtin_memcpy(dst+head, ring, n-head);
    return n;
}
probex_status_t probex_swo_command(uint8_t op, uint32_t arg, uint8_t *out, uint32_t cap, uint16_t *len);
bool probex_swo_owned(void);
void probex_swo_reset(void);
#ifdef PROBEX_SWO_REQUIRES_SWD
bool probex_swo_held(void);
#endif
