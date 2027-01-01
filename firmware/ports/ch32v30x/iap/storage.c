/* SPDX-License-Identifier: BSD-3-Clause */
#include "ch32v30x.h"
#include "iap.h"
#include <string.h>

struct metadata {
    uint32_t state, length, crc, check, seal;
};
#define META ((const volatile struct metadata *)META_BASE)
#define SEAL 0x317ac35aU

static uint32_t crc32(const void *buf, uint32_t n)
{
    const uint8_t *p = buf;
    uint32_t crc = ~0U;
    while (n--) {
        crc ^= *p++;
        for (unsigned i = 0; i < 8; i++)
            crc = (crc >> 1) ^ ((0U - (crc & 1)) & 0xedb88320U);
    }
    return ~crc;
}
enum state boot_state(void)
{
    struct metadata m = *META;
    if (m.seal != SEAL || m.check != crc32(&m, 12))
        return IAP_INVALID;
    if (m.state == IAP_UPDATING)
        return IAP_UPDATING;
    if ((m.state != IAP_READY && m.state != IAP_REQUEST) || !m.length || m.length > APP_SIZE ||
        m.crc != crc32((void *)APP_BASE, m.length))
        return IAP_INVALID;
    return m.state;
}
static bool store(uintptr_t addr, const void *src, unsigned bytes)
{
    FLASH_Unlock();
    FLASH_ClearFlag(FLASH_FLAG_EOP | FLASH_FLAG_WRPRTERR);
    bool ok = FLASH_ErasePage(addr) == FLASH_COMPLETE;
    if (ok && bytes == PAGE_SIZE) {
        FLASH_Lock();
        return FLASH_ROM_WRITE(addr, (uint32_t *)src, bytes) == FLASH_COMPLETE &&
               !memcmp((void *)addr, src, bytes);
    }
    for (unsigned i = 0; ok && i < bytes; i += 4) {
        uint32_t word;
        memcpy(&word, (const uint8_t *)src + i, 4);
        if (word != UINT32_MAX)
            ok = FLASH_ProgramWord(addr + i, word) == FLASH_COMPLETE;
        ok = ok && *(volatile uint32_t *)(addr + i) == word;
    }
    FLASH_Lock();
    return ok;
}
bool record(enum state state, uint32_t length)
{
    if (length > APP_SIZE || (!length) != (state == IAP_UPDATING))
        return false;
    struct metadata m = {state, length, crc32((void *)APP_BASE, length), 0, SEAL};
    m.check = crc32(&m, 12);
    return store(META_BASE, &m, sizeof m) && boot_state() == state;
}
bool request_iap(void)
{
    return boot_state() == IAP_READY && record(IAP_REQUEST, META->length);
}
bool program_page(uint32_t offset, const uint32_t *data)
{
    return offset % PAGE_SIZE == 0 && offset <= APP_SIZE - PAGE_SIZE &&
           store(APP_BASE + offset, data, PAGE_SIZE);
}
bool matches(uint32_t offset, const uint8_t *bytes, uint32_t count)
{
    return offset <= APP_SIZE && count <= APP_SIZE - offset &&
           !memcmp((void *)(APP_BASE + offset), bytes, count);
}
bool restore_application(void)
{
    return boot_state() == IAP_REQUEST && record(IAP_READY, META->length);
}
