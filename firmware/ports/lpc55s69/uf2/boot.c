// SPDX-License-Identifier: BSD-3-Clause
#include "update.h"
#include "probex_pal.h"
#include "probex_usb.h"
#include "fsl_iap.h"
#include "usbd_core.h"
#include "usbd_msc.h"
#include <string.h>

extern void lpc55_init(void);
static flash_config_t flash;
static bool ready;
static volatile bool complete;
static volatile uint32_t last_write;

static bool allowed(uint32_t addr)
{
    return ready && addr >= APP && addr < LIMIT && addr % PAGE == 0;
}

bool page_read(uint32_t addr, uint8_t *data)
{
    /* Erased pages do not contain valid ECC. Never dereference an
     * unverified slot, even during recovery from an interrupted write. */
    if (!allowed(addr)) return false;
    if (addr == ACTIVE_META &&
        FLASH_VerifyErase(&flash, addr, PAGE) == kStatus_Success) return false;
    return FLASH_Read(&flash, addr, data, PAGE) == kStatus_Success;
}

bool page_erase(uint32_t addr)
{
    if (!allowed(addr)) return false;
    if (FLASH_VerifyErase(&flash, addr, PAGE) == kStatus_Success) return true;
    return FLASH_Erase(&flash, addr, PAGE, kFLASH_ApiEraseKey) == kStatus_Success &&
           FLASH_VerifyErase(&flash, addr, PAGE) == kStatus_Success;
}

bool page_write(uint32_t addr, const uint8_t *data)
{
    static _Alignas(16) uint8_t check[PAGE];
    return page_erase(addr) && FLASH_Program(&flash, addr, data, PAGE) == kStatus_Success &&
           page_read(addr, check) && !memcmp(data, check, PAGE);
}

#define SIZE_CONFIG (9 + MSC_DESCRIPTOR_LEN)
#define CONFIG(desc, mps) desc(SIZE_CONFIG, 1, 1, USB_CONFIG_BUS_POWERED, 250), \
                          MSC_DESCRIPTOR_INIT(0, 2, 0x81, mps, 0)
static const uint8_t dev[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0, 0, 0, 0x34b7, 0x80a6, 0x0200, 1)
};
static const uint8_t qual[] = { USB_DEVICE_QUALIFIER_DESCRIPTOR_INIT(USB_2_0, 0, 0, 0, 1) };
static const uint8_t hs[] = { CONFIG(USB_CONFIG_DESCRIPTOR_INIT, 512) };
static const uint8_t fs[] = { CONFIG(USB_CONFIG_DESCRIPTOR_INIT, 64) };
static const uint8_t other_hs[] = { CONFIG(USB_OTHER_SPEED_CONFIG_DESCRIPTOR_INIT, 64) };
static const uint8_t other_fs[] = { CONFIG(USB_OTHER_SPEED_CONFIG_DESCRIPTOR_INIT, 512) };
static char serial[14] = "PXML-";
static const uint8_t *device(uint8_t speed) { (void)speed; return dev; }
static const uint8_t *quality(uint8_t speed) { (void)speed; return qual; }
static const uint8_t *config(uint8_t speed) { return speed == USB_SPEED_HIGH ? hs : fs; }
static const uint8_t *other(uint8_t speed) { return speed == USB_SPEED_HIGH ? other_hs : other_fs; }
static const char *strings(uint8_t speed, uint8_t index)
{
    (void)speed;
    static const char *const s[] = {"\x09\x04", "ProbeX", "ProbeX MCU-Link PA6 UF2", serial};
    return index < 4 ? s[index] : NULL;
}
static const struct usb_descriptor descriptors = {
    .device_descriptor_callback = device,
    .config_descriptor_callback = config,
    .device_quality_descriptor_callback = quality,
    .other_speed_descriptor_callback = other,
    .string_descriptor_callback = strings,
};

static void identity(void)
{
    uint32_t uid[4];
    if (probex_pal_read_uid_words(uid, 4) != 4) return;
    for (unsigned i = 0; i < 4; ++i) uid[i] = __REV(uid[i]);
    uint32_t crc = crc32_update(0, uid, sizeof(uid));
    for (unsigned i = 0; i < 8; ++i) serial[5+i] = "0123456789ABCDEF"[(crc >> (28-i*4)) & 15];
}

/* Serialise MSC and device requests in the single USB1 IRQ. Block other
 * interrupts during IAP. Only this foreground loop may seal or reboot. */
static bool accept(const uint8_t *data)
{
    uint32_t irq = probex_pal_irq_lock();
    bool ok = receive_block(data);
    if (ok) {
        last_write = probex_pal_cycles32_now();
        complete = transfer_complete();
    }
    probex_pal_irq_unlock(irq);
    return ok;
}

void usbd_msc_get_cap(uint8_t bus, uint8_t lun, uint32_t *count, uint32_t *size)
{
    (void)bus; (void)lun;
    *count = DISK_SECTORS;
    *size = PAGE;
}
int usbd_msc_sector_read(uint8_t bus, uint8_t lun, uint32_t sector, uint8_t *data, uint32_t len)
{
    (void)bus; (void)lun;
    if (sector >= DISK_SECTORS || len != PAGE) return -1;
    fat_read(sector, data);
    return 0;
}
int usbd_msc_sector_write(uint8_t bus, uint8_t lun, uint32_t sector, uint8_t *data, uint32_t len)
{
    (void)bus; (void)lun;
    if (sector >= DISK_SECTORS || len != PAGE) return -1;
    /* FAT housekeeping and unrelated files must remain writable. Two
     * surviving magic words also identify a damaged UF2 sector. CherryUSB
     * maps a failed write to WRITE FAULT and a failed command status. */
    uint32_t start[2], end;
    memcpy(start, data, sizeof(start));
    memcpy(&end, data + PAGE - 4, sizeof(end));
    unsigned matches = (start[0] == 0x0a324655) + (start[1] == 0x9e5d5157) + (end == 0x0ab16f30);
    if (matches < 2) return 0;
    return accept(data) ? 0 : -1;
}

/* Device-level vendor OUT requests do not claim or detach the MSC driver. */
static int vendor(uint8_t bus, struct usb_setup_packet *s, uint8_t **data, uint32_t *len)
{
    (void)bus;
    if (s->bmRequestType != 0x40 || s->wValue != 0x5041 || s->wIndex != 6) return -1;
    if (s->bRequest == 0x51 && !s->wLength && !complete) {
        transfer_clear();
        return 0;
    }
    return s->bRequest == 0x52 && s->wLength == PAGE && *len == PAGE && accept(*data) ? 0 : -1;
}

void probex_usb_vendor_in_aborted(void) {}
void probex_usb_on_hw_bus_reset(void)
{
    /* Reset releases an incomplete file. Do not cancel a pending commit
     * or lose the last asynchronous error on re-enumeration. */
    if (!complete && (transfer_status() == UPDATE_RECEIVING ||
                      transfer_status() == UPDATE_CONFLICT ||
                      transfer_status() == UPDATE_INVALID ||
                      transfer_status() == UPDATE_FLASH_ERROR))
        transfer_clear();
}
bool probex_usb_on_ep0_setup_precheck(uint8_t bus, const uint8_t *s, bool *drain)
{
    *drain = s[0] == 0 && s[1] == USB_REQUEST_SET_CONFIGURATION;
    if (*drain && (s[2] > 1 || s[3] || s[4] || s[5] || s[6] || s[7])) {
        usbd_ep_set_stall(bus, 0);
        usbd_ep_set_stall(bus, 0x80);
        return false;
    }
    return true;
}
static void event(uint8_t bus, uint8_t e) { (void)bus; (void)e; }

static _Noreturn void launch(void)
{
    const uint32_t *vectors = (const uint32_t *)APP;
    __disable_irq();
    SCB->VTOR = APP;
    __DSB();
    __ISB();
    __asm volatile("msr msp, %0\n bx %1" :: "r"(vectors[0]), "r"(vectors[1]) : "memory");
    __builtin_unreachable();
}

int main(void)
{
    bool requested = PA6_REQUEST[0] == REQUEST_UF2 && PA6_REQUEST[1] == ~REQUEST_UF2;
    PA6_REQUEST[0] = PA6_REQUEST[1] = 0;
    lpc55_init();
    __disable_irq();
    ready = FLASH_Init(&flash) == kStatus_Success && flash.PFlashPageSize == PAGE &&
            flash.PFlashBlockBase == 0 && flash.PFlashTotalSize >= LIMIT;
    if (!requested && ready && select_app()) launch();
    identity();
    static struct usbd_interface msc;
    uintptr_t base = 0;
    probex_pal_usb_hw_init(0, &base);
    usbd_desc_register(0, &descriptors);
    usbd_msc_init_intf(0, &msc, 2, 0x81);
    msc.vendor_handler = vendor;
    usbd_add_interface(0, &msc);
    if (usbd_initialize(0, base, event)) NVIC_SystemReset();
    __enable_irq();
    for (;;) {
        if (!complete) continue;
        __disable_irq();
        if (probex_pal_cycles32_now() - last_write >= SystemCoreClock / 2) {
            if (seal_transfer()) {
                usb_dc_deinit(0);
                uint32_t start = probex_pal_cycles32_now();
                while (probex_pal_cycles32_now() - start < SystemCoreClock / 20) {}
                NVIC_SystemReset();
            }
            complete = false; /* Keep the failure visible on the volume. */
        }
        __enable_irq();
    }
}
