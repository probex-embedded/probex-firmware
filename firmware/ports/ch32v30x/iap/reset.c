// SPDX-License-Identifier: BSD-3-Clause
#include "ch32v30x.h"
#include "iap_lz4.inc"

// Before SDK startup sp and gp are undefined. Keep this a stackless leaf.
void reset(void)
{
    unsigned char *base = (unsigned char *)0x20000000;
    const unsigned char *s = block, *end = s + sizeof block;
    unsigned char *d = base, *limit = base + IMAGE_BYTES;
    while (s < end) {
        unsigned t = *s++, n = t >> 4;
        // Each token encodes literals followed by an optional back-reference.
        for (int match = 0; match <= 1; match++) {
            unsigned off = 0;
            if (match) {
                if (end - s < 2)
                    goto fail;
                off = s[0] + 256 * s[1];
                s += 2;
                if (!off || off > d - base)
                    goto fail;
                n = t & 15;
            }
            if (n == 15) {
                unsigned x;
                do {
                    if (s == end)
                        goto fail;
                    x = *s++;
                    n += x;
                } while (x == 255);
            }
            if (match)
                n += 4;
            if (n > limit - d)
                goto fail;
            // Copy forward so overlapping matches can repeat earlier bytes.
            if (match) {
                while (n--) {
                    *d = *(d - off);
                    d++;
                }
            } else {
                if (n > end - s)
                    goto fail;
                while (n--)
                    *d++ = *s++;
                if (s == end)
                    goto done;
            }
        }
    }
done:
    if (d == limit) {
        // SDK disables USBHS and emits fence.i before the SRAM jump.
        NVIC_DisableIRQ(USBHS_IRQn);
        return ((void (*)(void))0x20000000)();
    }
fail:
    for (;;) {
    }
}
