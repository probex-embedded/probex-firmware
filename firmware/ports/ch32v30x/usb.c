/* SPDX-License-Identifier: BSD-3-Clause */
#include "probex_usb.h"
#include "usbd_core.h"
#include "ch32v30x.h"
#include "ch32v30x_usb.h"

extern void __real_usbd_event_reset_handler(uint8_t bus);
extern void __real_usbd_event_ep0_setup_complete_handler(uint8_t bus, uint8_t *setup);

// The pinned DCD reports HS unconditionally, including after FS negotiation.
uint8_t __wrap_usbd_get_port_speed(uint8_t bus)
{
    (void)bus;
    return (USBHSD->SPEED_TYPE & USBHS_USB_SPEED_TYPE) == USBHS_USB_SPEED_HIGH
               ? USB_SPEED_HIGH : USB_SPEED_FULL;
}

extern int __real_usbd_ep_start_read(uint8_t bus, uint8_t ep, uint8_t *data, uint32_t len);

int __wrap_usbd_ep_start_read(uint8_t bus, uint8_t ep, uint8_t *data, uint32_t len)
{
    // Complete each bulk OUT packet even when a 64-byte FS write has no ZLP.
    if (ep == PROBER_USB_VENDOR_OUT_EP || ep == PROBER_USB_CDC_OUT_EP) {
        uint32_t mps = usbd_get_ep_mps(bus, ep);
        if (mps && mps < len)
            len = mps;
    }
    return __real_usbd_ep_start_read(bus, ep, data, len);
}

void __wrap_usbd_event_reset_handler(uint8_t bus)
{
    // CH32 DCD has disabled every non-control endpoint before this callback.
    __real_usbd_event_reset_handler(bus);
    probex_usb_on_hw_bus_reset();
}
void __wrap_usbd_event_ep0_setup_complete_handler(uint8_t bus, uint8_t *setup)
{
    bool quiesce;
    if (!probex_usb_on_ep0_setup_precheck(bus, setup, &quiesce))
        return;
    if (quiesce) {
        USBHSD->ENDP_CONFIG = (1U << 16) | 1U;
        probex_usb_on_hw_bus_reset();
    }
    __real_usbd_event_ep0_setup_complete_handler(bus, setup);
}
