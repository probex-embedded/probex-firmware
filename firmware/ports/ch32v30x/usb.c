/* SPDX-License-Identifier: BSD-3-Clause */
#include "probex_usb.h"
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
    bool quiesce;
    if (!probex_usb_on_ep0_setup_precheck(bus, setup, &quiesce))
        return;
    if (quiesce) {
        USBHSD->ENDP_CONFIG = (1U << 16) | 1U;
        probex_usb_on_hw_bus_reset();
    }
    __real_usbd_event_ep0_setup_complete_handler(bus, setup);
}
