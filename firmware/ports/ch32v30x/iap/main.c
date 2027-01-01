/* SPDX-License-Identifier: BSD-3-Clause */
#include "ch32v30x.h"
#include "platform.h"
#include "iap.h"
#include "usbd_core.h"

static const uint8_t *device(uint8_t speed)
{
    static _Alignas(4) const uint8_t d[] = {18, 1, 0, 2, 0, 0, 0, 64, 0xb7, 0x34, 0x17, 0x83, 1, 0, 1, 2, 3, 1};
    return d;
}
static const uint8_t *config(uint8_t speed)
{
    static _Alignas(4) const uint8_t d[] = {9, 2, 32, 0, 1, 1, 0,  0x80, 50, 9, 4, 0,    0, 2,  255, 0,
                                0, 0, 7,  5, 2, 2, 64, 0,    0,  7, 5, 0x82, 2, 64, 0,   0};
    return d;
}
static const char *strings(uint8_t speed, uint8_t index)
{
    static const char *const s[] = {"\x09\x04", "ProbeX", "ProbeX CH32V317 IAP", "PX317-IAP-" LAYOUT_ID};
    return index < 4 ? s[index] : NULL;
}
static const struct usb_descriptor desc = {.device_descriptor_callback = device,
                                           .config_descriptor_callback = config,
                                           .string_descriptor_callback = strings};
static volatile bool exit_allowed;
// Read-only preflight for a standalone END. Bulk framing stays LinkE compatible.
static int query(uint8_t bus, struct usb_setup_packet *s, uint8_t **data, uint32_t *len)
{
    if (s->bmRequestType != 0xc0 || s->bRequest != 0x31 || s->wIndex || s->wValue || s->wLength != 1)
        return -1;
    (*data)[0] = exit_allowed;
    *len = 1;
    return 0;
}
static struct usbd_interface intf = {.vendor_handler = query};
static _Alignas(4) uint8_t rx[64], tx[4];
static volatile unsigned pending;
static volatile bool reset;
static void arm(void)
{
    usbd_ep_start_read(0, 2, rx, 64);
}
static void event(uint8_t bus, uint8_t e)
{
    if (e == USBD_EVENT_RESET) {
        reset = true;
        pending = 0;
    }
    if (e == USBD_EVENT_CONFIGURED)
        arm();
}
static void received(uint8_t bus, uint8_t ep, uint32_t n)
{
    exit_allowed = false;
    pending = n + 1;
}
static void sent(uint8_t bus, uint8_t ep, uint32_t n)
{
    arm();
}
static struct usbd_endpoint in = {.ep_addr = 0x82, .ep_cb = sent}, out = {.ep_addr = 2, .ep_cb = received};
extern void app_entry(void);
// LinkE can set this word at a breakpoint on __wrap_SystemInit after BSS clear.
volatile uint32_t force_iap;
// The pinned USBHS DCD reports high speed even when configured for FS.
uint8_t __wrap_usbd_get_port_speed(uint8_t bus)
{
    return USB_SPEED_FULL;
}

// The SDK mret enters user mode. Run the handoff while startup still
// has machine privilege to execute the application's CSR setup.
extern void __real_SystemInit(void);
void __wrap_SystemInit(void)
{
    __real_SystemInit();
    if (!platform_init())
        for (;;) {
        }
    // No timers, DMA or USB have been enabled on this reset-only handoff path.
    if (force_iap == 0x3171a9U)
        return;
    enum state state = boot_state();
    exit_allowed = state == IAP_REQUEST;
    if (state == IAP_READY) {
        log_text("APP\r\n");
        __disable_irq();
        NVIC_DisableIRQ(USBHS_IRQn);
        NVIC_ClearPendingIRQ(USBHS_IRQn);
        USART_Cmd(USART1, DISABLE);
        void (*start)(void) = app_entry;
        start();
        NVIC_SystemReset();
    }
}
int main(void)
{
    log_text("IAP\r\n");
    usbd_desc_register(0, &desc);
    usbd_add_interface(0, &intf);
    usbd_add_endpoint(0, &out);
    usbd_add_endpoint(0, &in);
    usbd_initialize(0, 0x40023400, event);
    for (;;) {
        if (reset) {
            reset = false;
            cancel_transfer();
        }
        if (!pending)
            continue;
        __disable_irq();
        unsigned size = pending;
        pending = 0;
        if (size && !reset) {
            enum result r = receive_frame(rx, size - 1);
            if (r == IAP_REBOOT)
                NVIC_SystemReset();
            tx[0] = r;
            usbd_ep_start_write(0, 0x82, tx, 2);
        }
        __enable_irq();
    }
}
