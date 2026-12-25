// SPDX-License-Identifier: BSD-3-Clause
/* Run the legacy TinyUF2 FAT writer with the unified image. */
#include "uf2.h"
#include <assert.h>
#include <stdio.h>

static uint8_t flash[UF2_AVAILABLE_BOARD_FLASH_SIZE];
static bool flushed;
uint32_t uf2_board_flash_size(void) { return sizeof(flash); }
void uf2_board_flash_flush(void) { flushed = true; }
void uf2_board_flash_read(uint32_t offset, void *data, uint32_t length)
{
    memcpy(data, flash + (offset - (BOARD_FLASH_APP_START - BOARD_FLASH_BASE_ADDRESS)), length);
}
void uf2_board_flash_write(uint32_t address, const void *data, uint32_t length)
{
    const uint32_t index = address - BOARD_FLASH_APP_START;
    assert(index <= sizeof(flash) - length);
    memcpy(flash + index, data, length);
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    FILE *image = fopen(argv[1], "rb"), *bin = fopen(argv[2], "rb");
    assert(image && bin);
    UF2_Block block;
    WriteState state = {0};
    uf2_init();
    while (fread(&block, sizeof(block), 1, image) == 1)
        assert(uf2_write_block(0, (uint8_t *)&block, &state) == 512);
    assert(feof(image) && flushed && state.numWritten == state.numBlocks);
    uint32_t size = 0;
    int b;
    while ((b = fgetc(bin)) != EOF) {
        assert(size < sizeof(flash) && flash[size] == b);
        ++size;
    }
    assert(feof(bin) && (size + 255) / 256 == state.numBlocks);
    fclose(bin);
    fclose(image);
    puts("Legacy Lite TinyUF2 accepted the unified image, binary matches");
}
