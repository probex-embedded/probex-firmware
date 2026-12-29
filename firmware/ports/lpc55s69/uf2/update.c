// SPDX-License-Identifier: BSD-3-Clause
#include "update.h"
#include <string.h>

_Static_assert(APP + CAPACITY == ACTIVE_META, "single application slot");
_Static_assert(sizeof(image_t) == 16, "manifest format");
static _Alignas(16) uint8_t page[PAGE];
static image_t receiving;
static uint32_t received;
/* Adjacent UF2 blocks share a 512-byte IAP page. Keep a small direct-
 * mapped cache of unmatched halves. On a collision write the incoming
 * half to its own application page, then merge its mate by readback.
 * RAM stays bounded even when every odd block arrives first. */
enum { HALF_SLOTS = 64 };
static uint8_t mask[CAPACITY / PAGE];
static uint8_t half[HALF_SLOTS][PAGE / 2];
static uint16_t owner[HALF_SLOTS]; /* page number + 1, zero means free */
static bool invalidated;

uint32_t crc32_update(uint32_t crc, const void *data, unsigned size)
{
    const uint8_t *p = data;
    crc = ~crc;
    while (size--) {
        crc ^= *p++;
        for (unsigned i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}

static bool sane(const image_t *m)
{
    return m->magic == MANIFEST && m->board == PA6_ID && m->size >= 2 * PAGE &&
           m->size <= CAPACITY && m->size % PAGE == 0;
}

static bool verify(const image_t *m)
{
    uint32_t crc = 0;
    for (unsigned pos = 0; pos < m->size; pos += PAGE) {
        if (!page_read(APP + pos, page)) return false;
        if (pos == 0) {
            uint32_t v[2];
            memcpy(v, page, sizeof(v));
            if (v[0] != 0x20031800 || !(v[1] & 1) ||
                v[1] < APP + PAGE || v[1] >= APP + m->size) return false;
        }
        crc = crc32_update(crc, page, PAGE);
    }
    return crc == m->crc;
}

bool select_app(void)
{
    image_t current;
    if (!page_read(ACTIVE_META, page)) return false;
    memcpy(&current, page, sizeof(current));
    return sane(&current) && verify(&current);
}

void transfer_clear(void)
{
    memset(mask, 0, sizeof(mask));
    memset(owner, 0, sizeof(owner));
    invalidated = false;
    received = 0;
}

/* Invalidate before the first destructive operation, never for a lone
 * buffered block. After a power cut, boot stays in UF2 until a complete
 * verified image has been committed. Never read a partially erased page. */
static bool write_application_page(unsigned index)
{
    if (!invalidated) {
        if (!page_erase(ACTIVE_META)) return false;
        invalidated = true;
    }
    if (page_write(APP + index * PAGE, page)) return true;
    transfer_clear();
    return false;
}

bool receive_block(const uint8_t *sector)
{
    uint32_t h[8], tags[7], end;
    memcpy(h, sector, sizeof(h));
    memcpy(tags, sector + 288, sizeof(tags));
    memcpy(&end, sector + 508, 4);
    /* UF2 family + extension tags: device type, PA6 length/CRC, terminator. */
    image_t m = {MANIFEST, tags[1], tags[3], tags[4]};
    if (h[0] != 0x0a324655 || h[1] != 0x9e5d5157 || end != 0x0ab16f30 ||
        h[2] != 0xa000 || h[7] != 0x2abc77ec || h[4] != 256 ||
        tags[0] != 0xc8a72908 || tags[2] != 0x6192df10 ||
        tags[5] != MANIFEST || tags[6] || !sane(&m) ||
        h[6] != m.size / 256 || h[5] >= h[6] || h[3] != APP + h[5] * 256)
        return false;
    if (!received) receiving = m;
    else if (memcmp(&receiving, &m, sizeof(m))) return false;

    const unsigned i = h[5] / 2;
    const unsigned slot = i % HALF_SLOTS;
    const unsigned offset = (h[5] & 1U) * 256;
    const unsigned bit = 1U << (h[5] & 1U);
    const uint8_t *payload = sector + 32;
    const bool cached = owner[slot] == i + 1U;
    if (mask[i] & bit) {
        if (cached) return !memcmp(half[slot], payload, 256);
        return page_read(APP + i * PAGE, page) && !memcmp(page + offset, payload, 256);
    }

    if (!mask[i] && !owner[slot]) {
        memcpy(half[slot], payload, 256);
        owner[slot] = i + 1U;
    } else {
        if (cached) {
            memcpy(page + (offset ^ 256), half[slot], 256);
        } else if (!mask[i]) {
            memset(page, 0xff, PAGE);
        } else if (!page_read(APP + i * PAGE, page)) {
            return false;
        }
        memcpy(page + offset, payload, 256);
        if (!write_application_page(i)) return false;
        if (cached) owner[slot] = 0;
    }
    mask[i] |= bit;
    ++received;
    return true;
}

bool transfer_complete(void)
{
    return received && received == receiving.size / 256;
}

bool seal_transfer(void)
{
    if (!transfer_complete() || !verify(&receiving)) return false;
    memset(page, 0, PAGE);
    memcpy(page, &receiving, sizeof(receiving));
    return page_write(ACTIVE_META, page);
}
