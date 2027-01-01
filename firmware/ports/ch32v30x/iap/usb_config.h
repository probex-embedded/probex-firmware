/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef PROBEX_CH32_IAP_USB_CONFIG_H
#define PROBEX_CH32_IAP_USB_CONFIG_H

#include "usb_port_config.h"

#undef CONFIG_USB_PRINTF
#define CONFIG_USB_PRINTF(...) ((void)0)

#undef CONFIG_USB_DBG_LEVEL
#define CONFIG_USB_DBG_LEVEL 0

#endif /* PROBEX_CH32_IAP_USB_CONFIG_H */
