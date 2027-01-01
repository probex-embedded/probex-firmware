# SPDX-License-Identifier: BSD-3-Clause
project(probex VERSION ${PROBEX_VERSION} LANGUAGES C ASM)
include(cmake/probex_core.cmake)

set(PROBEX_BOARD "ch32v317" CACHE STRING "CH32V30x target board: ch32v317 or wchlinke")
if(NOT PROBEX_BOARD MATCHES "^(ch32v317|wchlinke)$")
    message(FATAL_ERROR "Unsupported CH32V30x PROBEX_BOARD=${PROBEX_BOARD}; expected ch32v317 or wchlinke")
endif()

set(port ${CMAKE_CURRENT_LIST_DIR})
set(gen ${CMAKE_CURRENT_BINARY_DIR}/generated)
include("${port}/sdk.cmake")
if(PROBEX_BOARD STREQUAL "wchlinke")
    set(lite_profile wchlinke)
    set(lite_profile_id 20)
    set(ch32_cdc_ring_size 2048U)
    set(ch32_rx_queue_count 4U)
    set(ch32_tx_slot_count 2U)
    set(ch32_board_defs PROBEX_BOARD_WCHLINKE=1)
    set(ch32_extra_sources "")
    # Fit the entire WCH-LinkE image inside the 120 KiB zero-wait Flash
    # (0x08002000..0x0801FFFF) so 144 MHz execution never reads non-zero-wait
    # extended Flash (whose access clock must stay <= 60 MHz).
    set(ch32_opt_flags -Oz -msave-restore)
else()
    set(lite_profile ch32v317)
    set(lite_profile_id 19)
    set(ch32_cdc_ring_size 8192U)
    set(ch32_rx_queue_count 12U)
    set(ch32_tx_slot_count 3U)
    set(ch32_board_defs "")
    set(ch32_extra_sources ${port}/iap/storage.c)
    set(ch32_opt_flags -Os)
endif()
set(TOOLCHAIN_VARIANT GNU)
set(HPM_BUILD_TYPE flash)
set(probex_debug_scan_backend wch_gpio)
set(probex_build_jtag_max_hz 0)
set(probex_build_cjtag_max_hz 0)
execute_process(COMMAND git rev-parse --short HEAD WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                OUTPUT_VARIABLE lite_revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
string(TIMESTAMP lite_build_utc "%Y-%m-%dT%H:%M:%SZ" UTC)
configure_file(cmake/probex_build_info.h.in generated/probex_build_info.h @ONLY)

include("${port}/layout.cmake")
find_package(Python3 REQUIRED COMPONENTS Interpreter)

add_executable(probex
    ${port}/startup.S
    ${port}/system.c
    ${port}/platform.c
    ${ch32_extra_sources}
    ${port}/pal.c
    ${port}/cdc.c
    ${port}/usb.c
    ${port}/wch.c
    boards/${PROBEX_BOARD}/board.c
    ${PROBEX_CORE_C_SOURCES}
    ${PROBEX_PORTABLE_MEM_SOURCE}
    ${sdk}/Peripheral/src/ch32v30x_gpio.c
    ${sdk}/Peripheral/src/ch32v30x_flash.c
    ${sdk}/Peripheral/src/ch32v30x_rcc.c
    ${sdk}/Peripheral/src/ch32v30x_usart.c
    ${sdk}/Peripheral/src/ch32v30x_iwdg.c
    ${usb}/core/usbd_core.c
    ${usb}/class/cdc/usbd_cdc_acm.c
    ${usb_dcd})

set(arch -march=rv32imafc_zicsr_zifencei -mabi=ilp32f)
set(ld ${CMAKE_CURRENT_BINARY_DIR}/probex.ld)
configure_file(${port}/flash.ld.in ${ld} @ONLY)

set_target_properties(probex PROPERTIES SUFFIX ".elf" LINK_DEPENDS "${ld}")
target_compile_options(probex PRIVATE ${arch} -std=gnu11 ${ch32_opt_flags} -g -ffunction-sections -fdata-sections)
target_link_options(probex PRIVATE ${arch} -nostartfiles -T${ld} -Wl,--gc-sections,-Map=probex.map
    -Wl,--wrap=usbd_get_port_speed,--wrap=usbd_ep_start_read
    -Wl,--wrap=usbd_event_reset_handler,--wrap=usbd_event_ep0_setup_complete_handler)
target_include_directories(probex PRIVATE boards/${PROBEX_BOARD} ${port} ${gen} ${PROBEX_CORE_INCLUDE_DIRS}
    ${usb}/common ${usb}/core ${usb}/class/cdc ${usb}/osal ${usb}/port/ch32/ch32hs
    ${sdk}/Core ${sdk}/Peripheral/inc)
target_compile_definitions(probex PRIVATE
    CH32V30x_D8C USB_NUM_BIDIR_ENDPOINTS=6
    ${ch32_board_defs}
    CH32_CDC_RING_SIZE=${ch32_cdc_ring_size}
    PROBEX_USB_PORT_CONFIG_HEADER="probex_usb_port_config.h"
    PROBEX_ENABLE_ARM=0 PROBEX_ENABLE_CJTAG=0
    CDC_OUT_BUFFER_SIZE=512U PROBEX_USB_OUT_PACKET_BYTES=512U
    PROBEX_WCH_LOW_SPEED_GPIO=1 PROBEX_WCH_DIRECT_SHORT=1 PROBEX_WCH_RVSWD_BURST=1
    PROBEX_WCH_RETRY_STATUS_READS=1 PROBEX_ENABLE_RISCV=1 PROBEX_ENABLE_WCH=1 PROBEX_WCH_SDI_NATIVE_CLOCK=1
    PROBEX_USE_SCAN_OVERLAY=0 PROBER_MAX_WIRE_PAYLOAD=2040U
    PROBER_USB_RX_QUEUE_BUFFER_COUNT=${ch32_rx_queue_count}
    PROBER_VENDOR_TX_SLOT_COUNT=${ch32_tx_slot_count})

option(CH32_TEST_SDI "Expose unqualified SDI rates for bench testing only" OFF)
if(CH32_TEST_SDI)
    target_compile_definitions(probex PRIVATE PROBEX_WCH_TEST_SDI=1)
endif()
set_source_files_properties(${port}/wch.c PROPERTIES COMPILE_OPTIONS "-O2;-mno-save-restore")
option(CH32_WIRE_TIMING "Capture RVSWD GPIO timestamps and fast loop cycle counts in SRAM" OFF)
if(CH32_WIRE_TIMING)
    target_compile_definitions(probex PRIVATE CH32_WIRE_TIMING=1)
endif()

add_custom_command(TARGET probex POST_BUILD BYPRODUCTS probex.hex probex.bin
    COMMAND ${CMAKE_SIZE} $<TARGET_FILE:probex>
    COMMAND ${CMAKE_OBJCOPY} -O ihex $<TARGET_FILE:probex> probex.hex
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:probex> probex.bin)
add_custom_command(TARGET probex POST_BUILD BYPRODUCTS probex.json
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_ch32_layout.py
            probex ${limit} ${PROJECT_VERSION} --board ${PROBEX_BOARD})
set_property(TARGET probex APPEND PROPERTY LINK_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_ch32_layout.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/scripts/ch32_iap.py")
