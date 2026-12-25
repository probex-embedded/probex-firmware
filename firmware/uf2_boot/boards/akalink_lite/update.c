// SPDX-License-Identifier: BSD-3-Clause
#include "uf2.h"
#include "update.h"

/* The SDK's buffered writer can erase the header on its final flush and
 * does not propagate NOR errors. Program each received page exactly once.
 * The first sector is erased before any other sector, even for reverse order. */
_Static_assert(AKALINK_SECTOR_SIZE == 16 * AKALINK_PAGE_SIZE, "two page bitmap bytes per sector");
_Static_assert(BOARD_FLASH_APP_START % AKALINK_SECTOR_SIZE == 0 &&
               UF2_AVAILABLE_BOARD_FLASH_SIZE % AKALINK_SECTOR_SIZE == 0, "whole sectors only");
_Static_assert(UF2_AVAILABLE_BOARD_FLASH_SIZE / AKALINK_PAGE_SIZE < MAX_BLOCKS, "UF2 page bitmap");

static bool write_page(const UF2_Block *block, WriteState *state)
{
    const uint32_t index = block->blockNo;
    const uint32_t signature = BOARD_UF2_SIGNATURE;
    if (block->flags != UF2_FLAG_FAMILYID || block->payloadSize != AKALINK_PAGE_SIZE ||
        block->numBlocks > UF2_AVAILABLE_BOARD_FLASH_SIZE / AKALINK_PAGE_SIZE ||
        index >= block->numBlocks ||
        (state->numBlocks && state->numBlocks != block->numBlocks) ||
        block->targetAddr != BOARD_FLASH_APP_START + index * AKALINK_PAGE_SIZE ||
        (index == 0 && memcmp(block->data, &signature, sizeof(signature)) != 0))
        return false;

    uint8_t *mask = &state->writtenMask[index / 8U];
    const uint8_t bit = 1U << (index % 8U);
    if (*mask & bit)
        return true;

    if (!state->numWritten) {
        state->numBlocks = block->numBlocks;
        if (!akalink_erase_sector(BOARD_FLASH_APP_START))
            return false;
    }
    /* A sector contains sixteen pages. Its bitmap is empty until the first write. */
    const uint32_t sector = block->targetAddr & ~(AKALINK_SECTOR_SIZE - 1U);
    const uint32_t pair = (index / 16U) * 2U;
    if (sector != BOARD_FLASH_APP_START && !state->writtenMask[pair] &&
        !state->writtenMask[pair + 1U] && !akalink_erase_sector(sector))
        return false;

    const uint32_t skip = index == 0 ? sizeof(signature) : 0U;
    if (!akalink_program(block->targetAddr + skip, block->data + skip, AKALINK_PAGE_SIZE - skip))
        return false;
    *mask |= bit;
    ++state->numWritten;
    return state->numWritten != state->numBlocks ||
           akalink_program(BOARD_FLASH_APP_START, &signature, sizeof(signature));
}

int __wrap_uf2_write_block(uint32_t lba, uint8_t *data, WriteState *state)
{
    (void)lba;
    const UF2_Block *block = (const UF2_Block *)data;
    if (state->aborted || block->magicStart0 != UF2_MAGIC_START0 ||
        block->magicStart1 != UF2_MAGIC_START1 || block->magicEnd != UF2_MAGIC_END ||
        !(block->flags & UF2_FLAG_FAMILYID) || block->familyID != BOARD_UF2_FAMILY_ID)
        return -1;
    if (!write_page(block, state)) {
        state->aborted = true;
        return -1;
    }
    return sizeof(*block);
}
