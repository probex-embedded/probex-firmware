/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef PROBEX_CH32_USB_PORT_CONFIG_H
#define PROBEX_CH32_USB_PORT_CONFIG_H

#include "board_config.h"
#include "platform.h"

#ifndef PROBER_USB_MANUFACTURER
#define PROBER_USB_MANUFACTURER "ProbeX"
#endif

#ifndef PROBER_USB_PRODUCT
#define PROBER_USB_PRODUCT CH32_USB_PRODUCT
#endif

#ifndef PROBER_USB_SERIAL_PREFIX
#define PROBER_USB_SERIAL_PREFIX CH32_USB_SERIAL_PREFIX
#endif

#define CONFIG_USB_HS
#define PROBEX_USB_HS_AVAILABLE() platform_has_hse()
#define CONFIG_USB_ALIGN_SIZE 4
#define CONFIG_USBDEV_EP_NUM 6
#define CONFIG_USBDEV_REQUEST_BUFFER_LEN 512
#define CONFIG_USBDEV_MAX_BUS 1
#define CONFIG_USBDEV_ADVANCE_DESC

/* Keep USB DMA descriptors and packet buffers 4-byte aligned in internal SRAM. */
#define USB_NOCACHE_RAM_SECTION
#define CONFIG_USB_PRINTF(...) ((void)0)
#define CONFIG_USB_DBG_LEVEL 0

#endif
