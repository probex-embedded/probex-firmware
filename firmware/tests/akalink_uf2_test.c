// SPDX-License-Identifier: BSD-3-Clause
/* Exercise the loader's real MSC write entry with a NOR that rejects rewrites. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "uf2.h"
#include "update.h"

_Static_assert(BOARD_FLASH_APP_START + UF2_AVAILABLE_BOARD_FLASH_SIZE == 0x800fe000UL, "preserve 8 KiB");
static uint8_t flash[UF2_AVAILABLE_BOARD_FLASH_SIZE];
static unsigned operations, fail_at;
int __wrap_uf2_write_block(uint32_t, uint8_t *, WriteState *);

bool akalink_erase_sector(uint32_t address)
{
    const uint32_t offset = address - BOARD_FLASH_APP_START;
    assert(offset % AKALINK_SECTOR_SIZE == 0 && offset <= sizeof(flash) - AKALINK_SECTOR_SIZE);
    if (++operations == fail_at)
        return false;
    memset(flash + offset, 0xff, AKALINK_SECTOR_SIZE);
    return true;
}

bool akalink_program(uint32_t address, const void *data, uint32_t length)
{
    const uint32_t offset = address - BOARD_FLASH_APP_START;
    assert(length && length <= AKALINK_PAGE_SIZE && offset <= sizeof(flash) - length);
    if (++operations == fail_at)
        return false;
    for (uint32_t i = 0; i < length; ++i)
        assert(flash[offset + i] == 0xff);
    memcpy(flash + offset, data, length);
    return true;
}

static bool valid(void)
{
    uint32_t signature;
    memcpy(&signature, flash, sizeof(signature));
    return signature == BOARD_UF2_SIGNATURE;
}

static int send_block(WriteState *s, UF2_Block *b)
{
    return __wrap_uf2_write_block(0, (uint8_t *)b, s);
}

static void transfer(UF2_Block *blocks, bool reverse, unsigned stop)
{
    WriteState state = {0};
    const unsigned count = blocks->numBlocks;
    for (unsigned i = 0; i < stop; ++i) {
        UF2_Block *b = blocks + (reverse ? count - i - 1 : i);
        assert(send_block(&state, b) == 512);
        const unsigned before = operations;
        assert(send_block(&state, b) == 512 && operations == before);
        assert(state.numWritten == i + 1 && valid() == (i + 1 == count));
    }
    if (count == stop) {
        for (unsigned i = 0; i < count; ++i)
            assert(!memcmp(flash + i * 256, blocks[i].data, 256));
    }
}

static void reject(UF2_Block b)
{
    WriteState state = {0};
    const unsigned before = operations;
    assert(send_block(&state, &b) < 0 && operations == before);
}

static void check(const char *path)
{
    FILE *file = fopen(path, "rb");
    assert(file);
    UF2_Block *blocks = calloc(sizeof(flash)/256, sizeof(*blocks));
    assert(blocks);
    const unsigned n = fread(blocks, sizeof(*blocks), sizeof(flash)/256, file);
    assert(n > 32 && n == blocks->numBlocks && fgetc(file) == EOF);
    fclose(file);
    UF2_Block b = blocks[0];
    b.data[0] ^= 1;
    reject(b);
    b = blocks[0]; b.familyID ^= 1; reject(b);
    b = blocks[0]; b.payloadSize = 0; reject(b);
    b = blocks[0]; b.targetAddr -= 256; reject(b);
    b = blocks[0]; b.targetAddr += sizeof(flash); reject(b);
    b = blocks[0]; b.numBlocks = sizeof(flash)/256 + 1; reject(b);
    b = blocks[0]; b.blockNo = n; reject(b);
    transfer(blocks, false, n);
    transfer(blocks, true, 19); /* power loss with block zero still missing */
    transfer(blocks, false, 24); /* power loss after block zero */
    transfer(blocks, true, n);
    WriteState interrupted = {0};
    fail_at = operations + 2;
    assert(send_block(&interrupted, blocks) < 0 && interrupted.aborted && !valid());
    assert(send_block(&interrupted, blocks + 1) < 0);
    fail_at = 0;
    transfer(blocks, false, n);
    free(blocks);
    printf("%s: upgrade, rollback, duplicates, interruption, NOR failure and recovery passed\n", path);
}

int main(int argc, char **argv)
{
    assert(argc >= 2);
    for (int i = 1; i < argc; ++i)
        check(argv[i]);
}
