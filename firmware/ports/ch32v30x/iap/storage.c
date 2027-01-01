/* SPDX-License-Identifier: BSD-3-Clause */
#include "ch32v30x.h"
#include "iap.h"
#include <string.h>

struct metadata {
    uint32_t state, length, crc, check, seal;
};
#define META ((const volatile struct metadata *)META_BASE)
#define SEAL 0x317ac35aU
#define APP_VEC_OFFSET 0x40U
#define APP_VEC_COUNT 104U
#define APP_ID_OFFSET 0x1e0U
#define APP_ID_MAX_LEN 64U
#define APP_VEC_RESERVED_LOW_MASK 0xacd2U
#define APP_VEC_RESERVED_HI_INDEX 64U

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
bool valid_application(uint32_t length)
{
    static const char id_prefix[] = "PX:ch32v317:19:" LAYOUT_ID ":";
    const uint32_t prefix_len = (uint32_t)(sizeof id_prefix - 1U);
    if (length < APP_ID_OFFSET + prefix_len + 6U || length > APP_SIZE)
        return false;

    const uint8_t *img = (const uint8_t *)APP_BASE;
    const uint32_t *w = (const uint32_t *)APP_BASE;

    // Independent expected image length embedded by the linker.
    if (w[1] != length || w[2] != ~length)
        return false;

    // Board, profile, layout and version identity string after the D8C vector table.
    if (memcmp(img + APP_ID_OFFSET, id_prefix, prefix_len) != 0)
        return false;
    uint32_t id_pos = APP_ID_OFFSET + prefix_len;
    uint32_t id_limit = APP_ID_OFFSET + APP_ID_MAX_LEN;
    if (id_limit > length)
        id_limit = length;
    bool has_digit = false;
    while (id_pos < id_limit && img[id_pos] != '\0') {
        uint8_t c = img[id_pos++];
        if (c >= '0' && c <= '9')
            has_digit = true;
        else if (c != '.')
            return false;
    }
    if (!has_digit || id_pos >= id_limit)
        return false;
    uint32_t code_min = (id_pos + 2U) & ~1U;
    if (code_min + 2U > length)
        return false;

    // Entry instruction must be a forward RV32I `j handle_reset` (jal x0, +imm) landing in code.
    uint32_t entry = w[0];
    if ((entry & 0x80000fffU) != 0x06fU)
        return false;
    uint32_t rel = (entry & 0x000ff000U) | ((entry & 0x00100000U) >> 9) | ((entry & 0x7fe00000U) >> 20);
    if (rel < code_min || rel + 2U > length)
        return false;

    // D8C vector table at +0x40: entry 0 == _start, reserved slots == 0, handlers inside code.
    const uint32_t *vec = w + APP_VEC_OFFSET / 4U;
    if (vec[0] != APP_LINK_BASE)
        return false;
    uint32_t code_lo = APP_LINK_BASE + code_min;
    uint32_t code_hi = APP_LINK_BASE + length - 2U;
    for (unsigned i = 1; i < APP_VEC_COUNT; i++) {
        uint32_t v = vec[i];
        bool reserved = (i < 16U && ((APP_VEC_RESERVED_LOW_MASK >> i) & 1U)) ||
                        i == APP_VEC_RESERVED_HI_INDEX;
        if (reserved ? v != 0U : (v < code_lo || v > code_hi || (v & 1U)))
            return false;
    }
    return true;
}
enum state boot_state(void)
{
    struct metadata m = *META;
    if (m.seal != SEAL || m.check != crc32(&m, 12))
        return IAP_INVALID;
    if (m.state == IAP_UPDATING)
        return IAP_UPDATING;
    if ((m.state != IAP_READY && m.state != IAP_REQUEST) || !m.length || m.length > APP_SIZE ||
        !valid_application(m.length) || m.crc != crc32((void *)APP_BASE, m.length))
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
    if (state != IAP_UPDATING && !valid_application(length))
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
