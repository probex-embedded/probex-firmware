// SPDX-License-Identifier: BSD-3-Clause
// Optional RAM-only installer for an upstream debugger. Never linked into the OTA.
#include "ch32v30x.h"
#include "iap.h"
#include "../platform.h"
#include <string.h>

struct segment {
    uint32_t addr;
    uint32_t words[PAGE_SIZE / 4];
};
static const struct segment pages[] = {
#include "iap_pages.inc"
};
volatile unsigned install_status;
void SystemInit(void) {}
int main(void)
{
    __disable_irq();
    install_status = 1;
    if (!layout_matches(*(volatile uint32_t *)0x1ffff704, FLASH->OBR))
        goto done;
    install_status = 2;
    if (!record(IAP_UPDATING, 0))
        goto done;
    // Program the reset vector last. Never erase the gap between the segments.
    for (unsigned i = 0; i < sizeof pages / sizeof *pages; i++) {
        uint32_t a = pages[i].addr;
        if (a % PAGE_SIZE || !((a >= FLASH_BASE && a < APP_BASE) || (a >= APP_END && a < META_BASE)))
            goto done;
        install_status = a;
        FLASH_Unlock();
        FLASH_ClearFlag(FLASH_FLAG_EOP | FLASH_FLAG_WRPRTERR);
        FLASH_Status status = FLASH_ErasePage(a);
        FLASH_Lock();
        if (status != FLASH_COMPLETE ||
            FLASH_ROM_WRITE(a, (uint32_t *)pages[i].words, PAGE_SIZE) != FLASH_COMPLETE ||
            memcmp((void *)a, pages[i].words, PAGE_SIZE))
            goto done;
    }
    install_status = 0x317;
done:
    for (;;) {
    }
}
