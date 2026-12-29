// SPDX-License-Identifier: BSD-3-Clause
#include "update.h"
#include <string.h>

/* 8 MiB FAT16 superfloppy. Writes are a stream of UF2 blocks, not storage. */
static const char info[] =
    "UF2 Bootloader 2.0\r\nModel: ProbeX MCU-Link PA6\r\nBoard-ID: mcu_link_pa6\r\n";
/* Fixed file size keeps the directory entry stable as the status changes. */
static const char *const messages[] = {
    [UPDATE_IDLE] = "Ready",
    [UPDATE_RECEIVING] = "Receiving",
    [UPDATE_VERIFYING] = "Verifying",
    [UPDATE_INVALID] = "Invalid UF2 or incompatible PA6 layout",
    [UPDATE_CONFLICT] = "Different file or conflicting block. Reconnect before retrying",
    [UPDATE_FLASH_ERROR] = "Flash I/O failed. Reconnect and copy the complete file",
    [UPDATE_VERIFY_ERROR] = "Verification failed. Copy the complete file again",
    [UPDATE_COMMIT_ERROR] = "Manifest write failed. Copy the complete file again",
};
enum { INFO_LENGTH = 160 };

static void put16(uint8_t *p, unsigned v) { p[0] = v; p[1] = v >> 8; }
void fat_read(uint32_t lba, uint8_t *b)
{
    memset(b, 0, 512);
    if (lba == 0) {
        memcpy(b, "\xeb\x3c\x90" "MSDOS5.0", 11);
        put16(b+11, 512);
        b[13] = 1;
        put16(b+14, 1);
        b[16] = 2;
        put16(b+17, 64);
        put16(b+19, DISK_SECTORS);
        b[21] = 0xf8;
        put16(b+22, 64);
        put16(b+24, 32);
        put16(b+26, 64);
        b[36] = 0x80;
        b[38] = 0x29;
        memcpy(b+39, "XPA6PROBEX-UF2 FAT16   ", 23);
        put16(b+510, 0xaa55);
    } else if (lba == 1 || lba == 65) {
        memset(b, 0xff, 6);
        b[0] = 0xf8;
    } else if (lba == 129) {
        memcpy(b, "PROBEX-UF2 ", 11);
        b[11] = 8;
        memcpy(b+32, "INFO_UF2TXT", 11);
        b[43] = 0x21;
        put16(b+58, 2);
        put16(b+60, INFO_LENGTH);
    } else if (lba == 133) {
        memset(b, ' ', INFO_LENGTH);
        memcpy(b, info, sizeof(info)-1);
        const char *message = messages[transfer_status()];
        memcpy(b + sizeof(info)-1, message, strlen(message));
        memcpy(b + INFO_LENGTH-2, "\r\n", 2);
    }
}
