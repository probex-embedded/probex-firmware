/* SPDX-License-Identifier: BSD-3-Clause */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ch32v30x.h"
#include "iap.h"

_Alignas(4096) uint8_t flash[224 * 1024];
static uint8_t image_buf[224 * 1024];
static unsigned fail_at, operation;
static const uint8_t begin[] = {0x81, 2, 0, 0}, end[] = {0x83, 2, 0, 0};

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t encode_jal_x0(int32_t offset)
{
    uint32_t u = (uint32_t)offset;
    return 0x06fU | ((u & 0x100000U) << 11) | ((u & 0x0007feU) << 20) | ((u & 0x000800U) << 9) |
           (u & 0x0ff000U);
}

static void build_valid_image(uint8_t *buf, unsigned size)
{
    assert(size >= 516 && size <= APP_SIZE);
    for (unsigned i = 0; i < size; i++)
        buf[i] = (uint8_t)(i * 31 + (i >> 16));
    memset(buf, 0, 0x200);
    put32(buf + 0, encode_jal_x0(0x200));
    put32(buf + 4, size);
    put32(buf + 8, ~size);
    put32(buf + 0x40, APP_LINK_BASE);
    uint32_t tail_handler = APP_LINK_BASE + ((size - 2U) & ~1U);
    for (unsigned i = 1; i < 104; i++) {
        bool reserved = (i < 16 && ((0xacd2U >> i) & 1U)) || i == 64;
        if (!reserved)
            put32(buf + 0x40 + i * 4, i == 103 ? tail_handler : APP_LINK_BASE + 0x200U);
    }
    static const char id[] = "PX:ch32v317:19:" LAYOUT_ID ":0.7.1";
    memcpy(buf + 0x1e0, id, sizeof id);
}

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
static enum result send_chunk(unsigned op, unsigned pos, const uint8_t *src, unsigned n)
{
    uint8_t b[64] = {op, n, pos, pos >> 8};
    memcpy(b + 4, src, n);
    return receive_frame(b, n + 4);
}
static enum result block(unsigned op, unsigned pos, unsigned n)
{
    uint8_t payload[60];
    for (unsigned i = 0; i < n; i++)
        payload[i] = (uint8_t)((pos + i) * 31 + (pos >> 16));
    return send_chunk(op, pos, payload, n);
}
static void start(void)
{
    assert(receive_frame(begin, 4) == IAP_ACK);
    assert(boot_state() == IAP_UPDATING);
}
static enum result transfer_image(const uint8_t *img, unsigned size)
{
    start();
    for (unsigned op = 0x80; op <= 0x82; op += 2) {
        for (unsigned pos = 0; pos < size; pos += 60) {
            unsigned n = size - pos > 60 ? 60 : size - pos;
            assert(send_chunk(op, pos, img + pos, n) == IAP_ACK);
        }
    }
    return receive_frame(end, 4);
}
static void roundtrip(unsigned size)
{
    build_valid_image(image_buf, size);
    assert(transfer_image(image_buf, size) == IAP_REBOOT);
    assert(boot_state() == IAP_READY);
    for (unsigned i = size; i % PAGE_SIZE; i++)
        assert(((uint8_t *)APP_BASE)[i] == 255);
}
static void expect_rejected_and_reflash(const uint8_t *img, unsigned size)
{
    assert(transfer_image(img, size) == IAP_ERROR);
    assert(boot_state() == IAP_UPDATING);
    assert(receive_frame(end, 4) == IAP_ERROR);
    assert(boot_state() == IAP_UPDATING);
    roundtrip(4097);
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
    roundtrip(516);
    assert(request_iap());
    assert(boot_state() == IAP_REQUEST);
    // A power cycle resets the volatile state machine.
    assert(restore_application());
    assert(boot_state() == IAP_READY);
    *(uint8_t *)APP_BASE ^= 1;
    assert(boot_state() == IAP_INVALID);

    unsigned sizes[] = {516, 540, 541, 4095, 4096, 4097, 65536, 65581, 109544, APP_SIZE};
    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; i++)
        roundtrip(sizes[i]);

    // Short images must be rejected at END, leaving the device in IAP for reflash.
    unsigned short_sizes[] = {1, 59, 60, 61, 480, 510};
    for (unsigned i = 0; i < sizeof short_sizes / sizeof *short_sizes; i++) {
        build_valid_image(image_buf, 4096);
        expect_rejected_and_reflash(image_buf, short_sizes[i]);
    }

    // Truncated images (valid header/vectors/identity, but shorter than expected_len) must fail END.
    unsigned truncated_sizes[] = {516, 4096, 8191};
    for (unsigned i = 0; i < sizeof truncated_sizes / sizeof *truncated_sizes; i++) {
        build_valid_image(image_buf, 8192);
        expect_rejected_and_reflash(image_buf, truncated_sizes[i]);
    }

    // Extra trailing bytes beyond the linker-declared image size must also fail END.
    build_valid_image(image_buf, 4096);
    image_buf[4096] = 0xff;
    expect_rejected_and_reflash(image_buf, 4097);

    // Corrupted length complement, entry, vectors, or board identity must fail END and allow reflash.
    build_valid_image(image_buf, 4096);
    put32(image_buf + 8, 0);
    expect_rejected_and_reflash(image_buf, 4096);

    build_valid_image(image_buf, 4096);
    put32(image_buf + 0, 0x00000000U);
    expect_rejected_and_reflash(image_buf, 4096);

    build_valid_image(image_buf, 4096);
    put32(image_buf + 0, encode_jal_x0(0x40));
    expect_rejected_and_reflash(image_buf, 4096);

    build_valid_image(image_buf, 4096);
    put32(image_buf + 0, encode_jal_x0(-4));
    expect_rejected_and_reflash(image_buf, 4096);

    build_valid_image(image_buf, 4096);
    put32(image_buf + 0, encode_jal_x0(4096));
    expect_rejected_and_reflash(image_buf, 4096);

    build_valid_image(image_buf, 4096);
    put32(image_buf + 0x40, APP_LINK_BASE + 4);
    expect_rejected_and_reflash(image_buf, 4096);

    // WCH-LinkE factory magic in reserved vector slot 6 must be rejected.
    build_valid_image(image_buf, 4096);
    put32(image_buf + 0x40 + 6 * 4, 0x12345678U);
    expect_rejected_and_reflash(image_buf, 4096);

    // Missing or misaligned or out-of-range active handler must be rejected.
    build_valid_image(image_buf, 4096);
    put32(image_buf + 0x40 + 3 * 4, 0);
    expect_rejected_and_reflash(image_buf, 4096);

    build_valid_image(image_buf, 4096);
    put32(image_buf + 0x40 + 3 * 4, APP_LINK_BASE + 0x201U);
    expect_rejected_and_reflash(image_buf, 4096);

    build_valid_image(image_buf, 4096);
    put32(image_buf + 0x40 + 3 * 4, APP_LINK_BASE + 4096U);
    expect_rejected_and_reflash(image_buf, 4096);

    // Wrong board/profile/layout/version identity must be rejected.
    build_valid_image(image_buf, 4096);
    memcpy(image_buf + 0x1e0, "PX:wchlinke:20:134446848:0.7.1", 31);
    expect_rejected_and_reflash(image_buf, 4096);

    build_valid_image(image_buf, 4096);
    image_buf[0x1e0 + 25] = '\0';
    expect_rejected_and_reflash(image_buf, 4096);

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
        roundtrip(516);
        build_valid_image(image_buf, 4097);
        operation = 0;
        fail_at = cut;
        enum result r = receive_frame(begin, 4);
        for (unsigned op = 128; op <= 130 && r == IAP_ACK; op += 2)
            for (unsigned pos = 0; pos < 4097 && r == IAP_ACK; pos += 60)
                r = send_chunk(op, pos, image_buf + pos, 4097 - pos < 60 ? 4097 - pos : 60);
        if (r == IAP_ACK)
            r = receive_frame(end, 4);
        assert(r == IAP_ERROR && boot_state() != IAP_READY);
        fail_at = 0;
    }
    roundtrip(4097);
    for (unsigned i = 0; i < 8192; i++)
        assert(flash[i] == 0xa5);
    puts("CH32 IAP boundary and interrupted write replay passed");
}
