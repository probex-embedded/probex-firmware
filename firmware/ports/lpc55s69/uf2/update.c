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
static volatile update_status_t status;

update_status_t transfer_status(void)
{
    return status;
}

static bool reject(update_status_t reason)
{
    status = reason;
    return false;
}

static bool valid_vectors(const uint8_t *data, unsigned size)
{
    uint32_t v[2];
    memcpy(v, data, sizeof(v));
    return v[0] == 0x20031800 && (v[1] & 1) && v[1] >= APP + PAGE && v[1] < APP + size;
}

static bool valid_layout(const uint8_t *record)
{
    const uint32_t expected[] = {PA6_ID, MANIFEST, APP, ACTIVE_META};
    return !memcmp(record, expected, sizeof(expected));
}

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
        if (!pos && (!valid_vectors(page, m->size) || !valid_layout(page + 0x1f0)))
            return false;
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

static void discard_blocks(void)
{
    memset(mask, 0, sizeof(mask));
    memset(owner, 0, sizeof(owner));
    invalidated = false;
    received = 0;
}

void transfer_clear(void)
{
    discard_blocks();
    status = UPDATE_IDLE;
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
        return reject(UPDATE_INVALID);

    /* Reject a wrong first page before invalidating a working image in
     * normal copy order. Out-of-order pages still require full verification. */
    const uint8_t *payload = sector + 32;
    if ((!h[5] && !valid_vectors(payload, m.size)) ||
        (h[5] == 1 && !valid_layout(payload + 0xf0)))
        return reject(UPDATE_INVALID);
    if (!received) receiving = m;
    else if (memcmp(&receiving, &m, sizeof(m))) return reject(UPDATE_CONFLICT);

    const unsigned i = h[5] / 2;
    const unsigned slot = i % HALF_SLOTS;
    const unsigned offset = (h[5] & 1U) * 256;
    const unsigned bit = 1U << (h[5] & 1U);
    const bool cached = owner[slot] == i + 1U;
    if (mask[i] & bit) {
        if (!cached && !page_read(APP + i * PAGE, page)) return reject(UPDATE_FLASH_ERROR);
        if (memcmp(cached ? half[slot] : page + offset, payload, 256))
            return reject(UPDATE_CONFLICT);
        return true;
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
            return reject(UPDATE_FLASH_ERROR);
        }
        memcpy(page + offset, payload, 256);
        if (!write_application_page(i)) return reject(UPDATE_FLASH_ERROR);
        if (cached) owner[slot] = 0;
    }
    mask[i] |= bit;
    ++received;
    status = transfer_complete() ? UPDATE_VERIFYING : UPDATE_RECEIVING;
    return true;
}

bool transfer_complete(void)
{
    return received && received == receiving.size / 256;
}

bool seal_transfer(void)
{
    if (!transfer_complete()) return false;
    if (!verify(&receiving)) {
        discard_blocks();
        return reject(UPDATE_VERIFY_ERROR);
    }
    memset(page, 0, PAGE);
    memcpy(page, &receiving, sizeof(receiving));
    if (!page_write(ACTIVE_META, page)) {
        discard_blocks();
        return reject(UPDATE_COMMIT_ERROR);
    }
    return true;
}
