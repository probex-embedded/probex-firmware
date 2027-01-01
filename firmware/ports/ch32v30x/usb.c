/* SPDX-License-Identifier: BSD-3-Clause */
#include "probex_usb.h"
#include "usbd_core.h"
#include "ch32v30x.h"

extern void __real_usbd_event_reset_handler(uint8_t bus);
extern void __real_usbd_event_ep0_setup_complete_handler(uint8_t bus, uint8_t *setup);

void __wrap_usbd_event_reset_handler(uint8_t bus)
{
    // CH32 DCD has disabled every non-control endpoint before this callback.
    __real_usbd_event_reset_handler(bus);
    probex_usb_on_hw_bus_reset();
}
void __wrap_usbd_event_ep0_setup_complete_handler(uint8_t bus, uint8_t *setup)
{
    // The DCD unconditionally reports HS. Check the negotiated speed
    // before CherryUSB can configure 512-byte endpoints on a full-speed bus.
    if ((USBHSD->SPEED_TYPE & 3U) != 1U) {
        usbd_ep_set_stall(bus, 0x80);
        return;
    }
    bool quiesce;
    if (!probex_usb_on_ep0_setup_precheck(bus, setup, &quiesce))
        return;
    if (quiesce) {
        USBHSD->ENDP_CONFIG = (1U << 16) | 1U;
        probex_usb_on_hw_bus_reset();
    }
    __real_usbd_event_ep0_setup_complete_handler(bus, setup);
}
