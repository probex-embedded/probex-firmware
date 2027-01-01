/* SPDX-License-Identifier: BSD-3-Clause */
#include "iap.h"
#include <string.h>

static enum { IDLE, WRITING, VERIFYING, FAILED } phase;
static uint32_t page[PAGE_SIZE / 4], written, verified;

void cancel_transfer(void)
{
    if (phase != IDLE)
        phase = FAILED;
}

static enum result process(const uint8_t *p, uint32_t len)
{
    if (len < 4 || len > 64)
        return IAP_ERROR;
    unsigned op = p[0], n = p[1], offset = p[2] | (p[3] << 8);
    if (p[0] == 0x81 || p[0] == 0x83) {
        if (len != 4 || n != 2 || offset)
            return IAP_ERROR;
        if (p[0] == 0x81) {
            if (!record(IAP_UPDATING, 0))
                return IAP_ERROR;
            written = verified = 0;
            phase = WRITING;
            return IAP_ACK;
        }
        if (phase == IDLE && boot_state() == IAP_REQUEST) {
            // Restore the existing record without trusting any host-supplied size.
            return restore_application() ? IAP_REBOOT : IAP_ERROR;
        }
        return phase == VERIFYING && verified && verified == written && record(IAP_READY, written)
                   ? IAP_REBOOT
                   : IAP_ERROR;
    }
    if (!n || n + 4 != len)
        return IAP_ERROR;
    p += 4;
    if (op == 0x80) {
        if (phase != WRITING || offset != (uint16_t)written || n > APP_SIZE - written)
            return IAP_ERROR;
        while (n) {
            unsigned pos = written % PAGE_SIZE, chunk = PAGE_SIZE - pos;
            if (!pos)
                memset(page, 0xff, sizeof page);
            if (chunk > n)
                chunk = n;
            memcpy((uint8_t *)page + pos, p, chunk);
            written += chunk;
            p += chunk;
            n -= chunk;
            if (written % PAGE_SIZE == 0 && !program_page(written - PAGE_SIZE, page))
                return IAP_ERROR;
        }
        return IAP_ACK;
    }
    if (op != 0x82 || (phase != WRITING && phase != VERIFYING) || offset != (uint16_t)verified ||
        n > written - verified)
        return IAP_ERROR;
    if (phase == WRITING) {
        if (written % PAGE_SIZE && !program_page(written - written % PAGE_SIZE, page))
            return IAP_ERROR;
        phase = VERIFYING;
    }
    if (!matches(verified, p, n))
        return IAP_ERROR;
    verified += n;
    return IAP_ACK;
}
enum result receive_frame(const uint8_t *p, uint32_t len)
{
    enum result r = process(p, len);
    if (r != IAP_ACK)
        phase = FAILED;
    return r;
}
