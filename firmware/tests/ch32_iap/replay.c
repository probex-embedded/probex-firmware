/* SPDX-License-Identifier: BSD-3-Clause */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ch32v30x.h"
#include "iap.h"

_Alignas(4096) uint8_t flash[224 * 1024];
static unsigned fail_at, operation;
static const uint8_t begin[] = {0x81, 2, 0, 0}, end[] = {0x83, 2, 0, 0};
int FLASH_ErasePage(uintptr_t a)
{
    assert(a % PAGE_SIZE == 0);
    assert(a == META_BASE || (a >= APP_BASE && a <= APP_END - PAGE_SIZE));
    memset((void *)a, 255, PAGE_SIZE);
    return ++operation == fail_at;
}
int FLASH_ROM_WRITE(uintptr_t a, uint32_t *p, unsigned n)
{
    assert(a >= APP_BASE && a <= APP_END - PAGE_SIZE && n == PAGE_SIZE);
    for (unsigned i = 0; i < n; i += 256) {
        memcpy((void *)(a + i), (uint8_t *)p + i, 256);
        if (++operation == fail_at)
            return 1;
    }
    return 0;
}
int FLASH_ProgramWord(uintptr_t a, uint32_t word)
{
    assert(a >= META_BASE && a < META_BASE + 20);
    if (++operation == fail_at) {
        *(uint16_t *)a = (uint16_t)word;
        return 1;
    }
    memcpy((void *)a, &word, 4);
    return 0;
}
static enum result block(unsigned op, unsigned pos, unsigned n)
{
    uint8_t b[64] = {op, n, pos, pos >> 8};
    for (unsigned i = 0; i < n; i++)
        b[i + 4] = (pos + i) * 31 + (pos >> 16);
    return receive_frame(b, n + 4);
}
static void start(void)
{
    assert(receive_frame(begin, 4) == IAP_ACK);
    assert(boot_state() == IAP_UPDATING);
}
static void roundtrip(unsigned size)
{
    start();
    for (unsigned op = 0x80; op <= 0x82; op += 2) {
        for (unsigned pos = 0; pos < size; pos += 60) {
            unsigned n = size - pos > 60 ? 60 : size - pos;
            assert(block(op, pos, n) == IAP_ACK);
        }
    }
    assert(receive_frame(end, 4) == IAP_REBOOT);
    assert(boot_state() == IAP_READY);
    for (unsigned i = size; i % PAGE_SIZE; i++)
        assert(((uint8_t *)APP_BASE)[i] == 255);
}
#include "../../ports/ch32v30x/platform.h"
int main(void)
{
    for (unsigned mode = 0; mode < 8; mode++)
        assert(layout_matches(0x3173b568, mode << 7) == (mode == 2 || mode == 3));
    assert(!layout_matches(0x10310710, 0x100));
    assert(!layout_matches(0x3173b568, 0x101));

    memset(flash, 0xa5, sizeof flash);
    assert(boot_state() == IAP_INVALID);
    roundtrip(61);
    assert(request_iap());
    assert(boot_state() == IAP_REQUEST);
    // A power cycle resets the volatile state machine.
    assert(restore_application());
    assert(boot_state() == IAP_READY);
    *(uint8_t *)APP_BASE ^= 1;
    assert(boot_state() == IAP_INVALID);
    unsigned sizes[] = {1, 59, 60, 61, 4095, 4096, 4097, 65536, 65581, 109544, APP_SIZE};
    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; i++)
        roundtrip(sizes[i]);
    assert(!program_page(APP_SIZE, NULL));
    assert(!program_page(1, NULL));
    start();
    for (unsigned i = 0; i < APP_SIZE; i += 60)
        assert(block(128, i, APP_SIZE - i < 60 ? APP_SIZE - i : 60) == IAP_ACK);
    assert(block(128, APP_SIZE, 1) == IAP_ERROR);
    assert(receive_frame(end, 4) == IAP_ERROR);
    start();
    assert(block(128, 1, 1) == IAP_ERROR);
    start();
    assert(block(128, 0, 1) == IAP_ACK);
    assert(block(128, 0, 1) == IAP_ERROR);
    start();
    assert(block(128, 0, 0) == IAP_ERROR);
    start();
    assert(receive_frame(begin, 3) == IAP_ERROR);
    start();
    assert(receive_frame(end, 4) == IAP_ERROR);
    start();
    assert(block(128, 0, 5) == IAP_ACK);
    assert(block(130, 0, 6) == IAP_ERROR);
    start();
    assert(block(128, 0, 5) == IAP_ACK);
    assert(block(130, 0, 2) == IAP_ACK);
    assert(block(128, 5, 1) == IAP_ERROR);
    start();
    assert(block(128, 0, 5) == IAP_ACK);
    assert(receive_frame((uint8_t[]){130, 1, 0, 0, 1}, 5) == IAP_ERROR);
    assert(receive_frame(end, 4) == IAP_ERROR);
    start();
    cancel_transfer();
    assert(block(128, 0, 1) == IAP_ERROR);
    // Interrupt every erase, 256-byte programming step, and metadata half-word.
    for (unsigned cut = 1; cut <= 46; cut++) {
        roundtrip(1);
        operation = 0;
        fail_at = cut;
        enum result r = receive_frame(begin, 4);
        for (unsigned op = 128; op <= 130 && r == IAP_ACK; op += 2)
            for (unsigned pos = 0; pos < 4097 && r == IAP_ACK; pos += 60)
                r = block(op, pos, 4097 - pos < 60 ? 4097 - pos : 60);
        if (r == IAP_ACK)
            r = receive_frame(end, 4);
        assert(r == IAP_ERROR && boot_state() != IAP_READY);
        fail_at = 0;
    }
    roundtrip(4097);
    for (unsigned i = 0; i < 8192; i++)
        assert(flash[i] == 0xa5);
    for (uintptr_t a = APP_END; a < META_BASE; a++)
        assert(*(uint8_t *)a == 0xa5);
    puts("CH32 IAP boundary and interrupted write replay passed");
}
