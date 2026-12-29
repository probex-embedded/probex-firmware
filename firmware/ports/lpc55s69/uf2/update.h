// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum {
    PAGE = 512, APP = 0x10000, LIMIT = 0x90000,
    CAPACITY = LIMIT - APP - PAGE,
    ACTIVE_META = LIMIT - PAGE,
    PA6_ID = 0x36415058, MANIFEST = 0x33465850
};
typedef struct {
    uint32_t magic, board, size, crc;
} image_t;

/* The SDK reserves 0x20031800..0x20032fff as NOLOAD. The fault record
 * occupies the first 16 bytes. This pair is consumed before launching CPU1. */
#define PA6_REQUEST ((volatile uint32_t *)0x20032fe0U)
#define REQUEST_UF2 0x50585532U

/* Port callbacks. All access is in whole flash pages. */
bool page_read(uint32_t addr, uint8_t *data);
bool page_erase(uint32_t addr);
bool page_write(uint32_t addr, const uint8_t *data);

uint32_t crc32_update(uint32_t crc, const void *data, unsigned size);
bool select_app(void);
typedef enum {
    UPDATE_IDLE, UPDATE_RECEIVING, UPDATE_VERIFYING, UPDATE_INVALID,
    UPDATE_CONFLICT, UPDATE_FLASH_ERROR, UPDATE_VERIFY_ERROR, UPDATE_COMMIT_ERROR
} update_status_t;
update_status_t transfer_status(void);
bool receive_block(const uint8_t *sector);
bool transfer_complete(void);
void transfer_clear(void);
bool seal_transfer(void);
void fat_read(uint32_t sector, uint8_t *buffer);
#define DISK_SECTORS 16384U
