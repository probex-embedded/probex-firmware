/*
 * Copyright (c) 2026, ProbeX Contributors
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef PROBEX_CH32_USB_PORT_CONFIG_H
#define PROBEX_CH32_USB_PORT_CONFIG_H

#ifndef PROBER_USB_MANUFACTURER
#define PROBER_USB_MANUFACTURER "ProbeX"
#endif

#ifndef PROBER_USB_PRODUCT
#define PROBER_USB_PRODUCT "ProbeX CH32V317"
#endif

#ifndef PROBER_USB_SERIAL_PREFIX
#define PROBER_USB_SERIAL_PREFIX "PX317-"
#endif

#ifndef CONFIG_USB_HS
#define CONFIG_USB_DEVICE_FS
#endif
#define CONFIG_USB_ALIGN_SIZE 4
#define CONFIG_USBDEV_EP_NUM 6
#define CONFIG_USBDEV_REQUEST_BUFFER_LEN 512
#define CONFIG_USBDEV_MAX_BUS 1
#define CONFIG_USBDEV_ADVANCE_DESC

/* Keep USB DMA descriptors and packet buffers 4-byte aligned in internal SRAM. */
#define USB_NOCACHE_RAM_SECTION
#define CONFIG_USB_PRINTF(...) ((void)0)
#define CONFIG_USB_DBG_LEVEL 0

// MS OS 2.0 function subset for interface zero (older CherryUSB headers).
#define USB_MSOSV2_COMP_ID_FUNCTION_WINUSB_MULTI_DESCRIPTOR_LEN 28
#define USB_MSOSV2_COMP_ID_SET_HEADER_DESCRIPTOR_INIT(n) 10, 0, 0, 0, 0, 0, 3, 6, (n), 0
#define USB_MSOSV2_COMP_ID_FUNCTION_WINUSB_MULTI_DESCRIPTOR_INIT(i)                                          \
    8, 0, 2, 0, (i), 0, 28, 0, 20, 0, 3, 0, 'W', 'I', 'N', 'U', 'S', 'B', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
#define USB_BOS_HEADER_DESCRIPTOR_INIT(n, c) 5, 15, (n), 0, (c)
#define USB_BOS_CAP_PLATFORM_WINUSB_DESCRIPTOR_LEN 28
#define USB_BOS_CAP_PLATFORM_WINUSB_DESCRIPTOR_INIT(v, n)                                                    \
    28, 16, 5, 0, 0xdf, 0x60, 0xdd, 0xd8, 0x89, 0x45, 0xc7, 0x4c, 0x9c, 0xd2, 0x65, 0x9d, 0x9e, 0x64, 0x8a,  \
        0x9f, 0, 0, 3, 6, (n), 0, (v), 0

#endif
