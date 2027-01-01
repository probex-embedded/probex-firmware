# SPDX-License-Identifier: BSD-3-Clause
# Shared external dependency resolution for CH32V30x BL and App projects.
set(CH32V307_SDK_DIR "" CACHE PATH "Path to openwch/ch32v307 checkout (containing EVT/EXAM/SRC)")
set(PROBEX_CHERRYUSB_DIR "" CACHE PATH "Path to mainline CherryUSB v1.6.1 checkout (with port/ch32/ch32hs)")

set(sdk "${CH32V307_SDK_DIR}/EVT/EXAM/SRC")
if(NOT EXISTS "${sdk}/Peripheral/inc/ch32v30x.h")
    message(FATAL_ERROR "Set CH32V307_SDK_DIR to an openwch/ch32v307 checkout containing EVT/EXAM/SRC/Peripheral/inc/ch32v30x.h")
endif()

set(usb "${PROBEX_CHERRYUSB_DIR}")
set(usb_dcd_src "${usb}/port/ch32/ch32hs/usb_dc_usbhs.c")
if(NOT EXISTS "${usb}/core/usbd_core.c" OR NOT EXISTS "${usb_dcd_src}")
    message(FATAL_ERROR "Set PROBEX_CHERRYUSB_DIR to mainline CherryUSB v1.6.1 containing port/ch32/ch32hs/usb_dc_usbhs.c")
endif()

# CherryUSB v1.6.1 clears INT_FG before setting endpoint NAK/reading RX_LEN,
# which releases USBHS_INT_BUSY_EN too early at 480 Mbps HS and causes
# duplicate IN packets or overwritten OUT buffers. Defer INT_FG clearing to
# the end of each branch in a generated copy without modifying CherryUSB.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${usb_dcd_src}")
file(READ "${usb_dcd_src}" usb_dcd_code)
string(REPLACE "\r\n" "\n" usb_dcd_code "${usb_dcd_code}")
set(usb_dcd_patched "${usb_dcd_code}")
string(REPLACE
    "        USBHS_DEVICE->INT_FG = USBHS_TRANSFER_FLAG;\n\n        if (token == PID_IN) {"
    "        if (token == PID_IN) {"
    usb_dcd_patched "${usb_dcd_patched}")
string(REPLACE
    "    }\n\n    if (intflag & USBHS_SETUP_FLAG) {\n        USBHS_DEVICE->INT_FG = USBHS_SETUP_FLAG;\n        usbd_event_ep0_setup_complete_handler(0, (uint8_t *)&g_ch32_usbhs_udc.setup);\n    }\n\n    if (intflag & USBHS_DETECT_FLAG) {\n        USBHS_DEVICE->INT_FG = USBHS_DETECT_FLAG;\n"
    "        USBHS_DEVICE->INT_FG = USBHS_TRANSFER_FLAG;\n    } else if (intflag & USBHS_SETUP_FLAG) {\n        usbd_event_ep0_setup_complete_handler(0, (uint8_t *)&g_ch32_usbhs_udc.setup);\n        USBHS_DEVICE->INT_FG = USBHS_SETUP_FLAG;\n    } else if (intflag & USBHS_DETECT_FLAG) {\n"
    usb_dcd_patched "${usb_dcd_patched}")
string(REPLACE
    "        USBHS_DEVICE->UEP0_RX_CTRL = USBHS_EP_R_RES_ACK;\n    }\n}"
    "        USBHS_DEVICE->UEP0_RX_CTRL = USBHS_EP_R_RES_ACK;\n        USBHS_DEVICE->INT_FG = USBHS_DETECT_FLAG;\n    }\n}"
    usb_dcd_patched "${usb_dcd_patched}")
if(usb_dcd_patched STREQUAL usb_dcd_code)
    message(FATAL_ERROR "Unexpected CherryUSB port/ch32/ch32hs/usb_dc_usbhs.c IRQ structure")
endif()
# Select the PHY mode before the DCD enables the pull-up. IAP builds
# compile only the original full-speed branch.
string(REPLACE "USBHS_INT_BUSY_EN | USBHS_HIGH_SPEED;"
    "USBHS_INT_BUSY_EN | (PROBEX_USB_HS_AVAILABLE() ? USBHS_HIGH_SPEED : USBHS_FULL_SPEED);"
    usb_dcd_runtime "${usb_dcd_patched}")
if(usb_dcd_runtime STREQUAL usb_dcd_patched)
    message(FATAL_ERROR "Unexpected CherryUSB USBHS speed initialization")
endif()
set(usb_dcd "${CMAKE_CURRENT_BINARY_DIR}/generated/usb_dc_usbhs.c")
file(WRITE "${usb_dcd}" "${usb_dcd_runtime}")
