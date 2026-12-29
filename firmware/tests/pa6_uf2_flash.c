// SPDX-License-Identifier: BSD-3-Clause
/* Host-only flash model. Simulate interruption at any individual erase or
 * page program, including partial writes of the final manifest. */
#include "update.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t flash[LIMIT], original[LIMIT];
static unsigned operations, fail_at;
static bool cut(void) { return ++operations == fail_at; }

bool page_read(uint32_t addr, uint8_t *data)
{
    assert(addr >= APP && addr < LIMIT && !(addr % PAGE));
    memcpy(data, flash + addr, PAGE);
    return true;
}
bool page_erase(uint32_t addr)
{
    assert(addr >= APP && addr < LIMIT && !(addr % PAGE));
    bool interrupted = cut();
    memset(flash + addr, 0, interrupted ? 9 : PAGE);
    return !interrupted;
}
bool page_write(uint32_t addr, const uint8_t *data)
{
    if (!page_erase(addr)) return false;
    bool interrupted = cut();
    memcpy(flash + addr, data, interrupted ? 11 : PAGE);
    return !interrupted;
}

static unsigned load(const char *path, uint8_t *dst, unsigned limit)
{
    FILE *f = fopen(path, "rb");
    assert(f);
    unsigned size = fread(dst, 1, limit, f);
    assert(fgetc(f) == EOF && !ferror(f));
    fclose(f);
    return size;
}

static uint8_t blob[CAPACITY * 2];
int main(int argc, char **argv)
{
    assert(argc == 4);
    assert(load(argv[1], original, LIMIT) == LIMIT);
    unsigned size = load(argv[2], blob, sizeof(blob));
    assert(size && size % 1024 == 0);
    memcpy(flash, original, LIMIT);
    assert(select_app());
    uint8_t block[PAGE];
    const unsigned bad[] = {0,4,8,12,16,20,24,28,288,292,296,300+2,308,312,508};
    for (unsigned i = 0; i < sizeof(bad)/sizeof(*bad); ++i) {
        memcpy(block, blob, PAGE);
        block[bad[i]] ^= 0x80;
        assert(!receive_block(block));
    }
    assert(!operations);
    for (unsigned i = 0; i < size; i += PAGE) {
        memcpy(block, blob + i, PAGE);
        block[42] ^= 1;
        assert(receive_block(block));
    }
    assert(transfer_complete() && !seal_transfer() && !select_app());
    transfer_clear();
    memcpy(flash, original, LIMIT);
    /* The old pending manifest occupied the same address. It must
     * never qualify as proof that the application is intact. */
    flash[ACTIVE_META + 3] = '2';
    assert(!select_app());
    memcpy(flash, original, LIMIT);
    assert(receive_block(blob));
    assert(!seal_transfer() && select_app()); /* Unpaired, still in RAM. */
    transfer_clear();
    /* Exercise cache collisions with all second halves first. Verify
     * duplicates against both RAM and Flash, without extra writes. */
    for (int parity = 1; parity >= 0; --parity) {
        for (unsigned i = parity * PAGE; i < size; i += 2 * PAGE) {
            assert(!transfer_complete());
            assert(receive_block(blob+i));
            unsigned writes = operations;
            assert(receive_block(blob+i));
            memcpy(block, blob+i, PAGE);
            block[42] ^= 1;
            assert(!receive_block(block) && operations == writes);
        }
        if (parity) assert(!seal_transfer());
    }
    assert(!select_app() && seal_transfer());
    assert(select_app() && !memcmp(flash, original, APP));
    for (unsigned j = 0; j < size; j += PAGE)
        assert(!memcmp(flash + APP + j / 2, blob + j + 32, 256));

    /* Consecutive halves program each page once, plus one invalidation
     * and the erase/program of the manifest. Cut every one of these
     * operations. Reboot must not launch a partial image or copy pages. */
    unsigned steps = size / PAGE + 3;
    for (unsigned i = 1; i <= steps; ++i) {
        transfer_clear();
        memcpy(flash, original, LIMIT);
        operations = 0;
        fail_at = i;
        bool accepted = true;
        for (unsigned j = 0; accepted && j < size; j += PAGE)
            accepted = receive_block(blob+j);
        assert(!accepted || !seal_transfer());
        assert(operations == i);
        fail_at = 0;
        transfer_clear();
        assert(!select_app() && operations == i);
        assert(!memcmp(flash, original, APP));
    }
    operations = 0;
    for (unsigned j = 0; j < size; j += PAGE) assert(receive_block(blob+j));
    assert(seal_transfer() && operations == steps);
    assert(select_app() && operations == steps);
    flash[APP + 17] ^= 1;
    assert(!select_app());
    printf("PASS  malformed, duplicate, shuffled, bad CRC, missing blocks, %u direct-write cuts and re-upload\n", steps);
    FILE *disk = fopen(argv[3], "wb");
    assert(disk);
    for (unsigned lba = 0; lba < DISK_SECTORS; ++lba) {
        fat_read(lba, block);
        assert(fwrite(block, 1, PAGE, disk) == PAGE);
    }
    assert(!fclose(disk));
}
