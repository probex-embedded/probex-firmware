# SPDX-License-Identifier: BSD-3-Clause
project(probex VERSION ${PROBEX_VERSION} LANGUAGES C ASM)
include(cmake/probex_core.cmake)
set(WCH_EXAM "" CACHE PATH "CH32V307EVT/EVT/EXAM")
set(PROBEX_CHERRYUSB_DIR "" CACHE PATH "CherryUSB with CH32 USBHS port")
set(sdk ${WCH_EXAM}/SRC)
set(example ${WCH_EXAM}/USART/USART_Polling/User)
set(usb ${PROBEX_CHERRYUSB_DIR})
set(port ${CMAKE_CURRENT_LIST_DIR})
set(gen ${CMAKE_CURRENT_BINARY_DIR}/generated)
set(lite_profile ch32v317)
set(lite_profile_id 19)
set(TOOLCHAIN_VARIANT GNU)
set(HPM_BUILD_TYPE flash)
set(probex_debug_scan_backend wch_gpio)
set(probex_build_jtag_max_hz 0)
set(probex_build_cjtag_max_hz 0)
execute_process(COMMAND git rev-parse --short HEAD WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                OUTPUT_VARIABLE lite_revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
string(TIMESTAMP lite_build_utc "%Y-%m-%dT%H:%M:%SZ" UTC)
configure_file(cmake/probex_build_info.h.in generated/probex_build_info.h @ONLY)

set(CH32_BL_EXTRA_KIB 4 CACHE STRING "Tail pages reserved for IAP code, in KiB")
set(base 0x08000000)
math(EXPR app "${base}+8192")
math(EXPR meta "${base}+224*1024-4096")
math(EXPR limit "${meta}-${CH32_BL_EXTRA_KIB}*1024")
math(EXPR remainder "${limit}%4096")
if(remainder OR limit GREATER meta OR limit LESS_EQUAL app)
    message(FATAL_ERROR "Invalid CH32 boot extension")
endif()
configure_file(${port}/layout.h.in generated/layout.h @ONLY)
set(common
    ${sdk}/Startup/startup_ch32v30x_D8C.S
    ${example}/system_ch32v30x.c
    ${sdk}/Peripheral/src/ch32v30x_gpio.c
    ${sdk}/Peripheral/src/ch32v30x_flash.c
    ${sdk}/Peripheral/src/ch32v30x_rcc.c
    ${sdk}/Peripheral/src/ch32v30x_usart.c
    ${usb}/core/usbd_core.c
    ${usb}/port/ch32/usb_dc_usbhs.c
    ${port}/platform.c ${port}/iap/storage.c)
add_executable(iap ${common} ${port}/iap/main.c ${port}/iap/transfer.c)
add_executable(probex ${common} ${PROBEX_CORE_C_SOURCES} ${PROBEX_PORTABLE_MEM_SOURCE}
    ${usb}/class/cdc/usbd_cdc_acm.c ${sdk}/Peripheral/src/ch32v30x_iwdg.c
    ${port}/pal.c ${port}/cdc.c boards/ch32v317/board.c boards/ch32v317/wch.c)
foreach(target iap probex)
    if(target STREQUAL iap)
        set(origin ${base})
        set(alias ${base})
        set(end ${app})
        set(ram 32K)
        set(stack 4096)
        set(extension "")
        if(CH32_BL_EXTRA_KIB)
            set(extension ".extension : AT(${limit}) { *usbd_core.c.obj(.text* .rodata*) } > TAIL")
        endif()
    else()
        set(origin ${app})
        set(alias 0)
        set(end ${limit})
        set(ram 96K)
        set(stack 12288)
        set(extension "")
    endif()
    set(ld ${CMAKE_CURRENT_BINARY_DIR}/${target}.ld)
    configure_file(${port}/flash.ld.in ${ld} @ONLY)
    set_target_properties(${target} PROPERTIES SUFFIX ".elf" LINK_DEPENDS "${ld}")
    set(arch -march=rv32imafc_zicsr_zifencei -mabi=ilp32f)
    target_compile_options(${target} PRIVATE ${arch} -std=gnu11 -Os -g -ffunction-sections -fdata-sections)
    target_link_options(${target} PRIVATE ${arch} -nostartfiles -Wl,--wrap=usbd_get_port_speed -T${ld} -Wl,--gc-sections,-Map=${target}.map)
    target_include_directories(${target} PRIVATE ${port} ${gen} ${PROBEX_CORE_INCLUDE_DIRS}
        ${usb}/common ${usb}/core ${usb}/class/cdc ${usb}/port/ch32
        ${sdk}/Core ${sdk}/Debug ${sdk}/Peripheral/inc ${example})
    target_compile_definitions(${target} PRIVATE CH32V30x_D8C USB_NUM_BIDIR_ENDPOINTS=6
        PROBEX_USB_PORT_CONFIG_HEADER="probex_usb_port_config.h")
    add_custom_command(TARGET ${target} POST_BUILD BYPRODUCTS ${target}.hex
        COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${target}>
        COMMAND ${CMAKE_OBJCOPY} -O ihex $<TARGET_FILE:${target}> ${target}.hex)
endforeach()
target_compile_definitions(probex PRIVATE PROBEX_ENABLE_ARM=0 PROBEX_ENABLE_CJTAG=0
    CDC_OUT_BUFFER_SIZE=64U PROBEX_USB_OUT_PACKET_BYTES=64U PROBEX_WCH_LOW_SPEED_GPIO=1
    PROBEX_WCH_RETRY_STATUS_READS=1 PROBEX_ENABLE_RISCV=1 PROBEX_ENABLE_WCH=1 PROBEX_WCH_SDI_NATIVE_CLOCK=1
    PROBEX_USE_SCAN_OVERLAY=0 PROBER_MAX_WIRE_PAYLOAD=2040U
    PROBER_USB_RX_QUEUE_BUFFER_COUNT=34U PROBER_VENDOR_TX_SLOT_COUNT=3U)
add_custom_command(TARGET probex POST_BUILD BYPRODUCTS probex.bin
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:probex> probex.bin)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(iap_output generated/iap_pages.inc)
set(probex_output probex.json)
foreach(target iap probex)
    add_custom_command(TARGET ${target} POST_BUILD BYPRODUCTS ${${target}_output}
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_ch32_layout.py
                ${target} ${limit} ${PROJECT_VERSION})
endforeach()
target_link_options(iap PRIVATE -Wl,--wrap=SystemInit)
target_sources(probex PRIVATE ${port}/usb.c)
target_link_options(probex PRIVATE -Wl,--wrap=usbd_event_reset_handler,--wrap=usbd_event_ep0_setup_complete_handler)
option(CH32_TEST_SDI "Expose unqualified SDI rates for bench testing only" OFF)
if(CH32_TEST_SDI)
    target_compile_definitions(probex PRIVATE PROBEX_WCH_TEST_SDI=1)
endif()
set_source_files_properties(boards/ch32v317/wch.c PROPERTIES COMPILE_OPTIONS -O2)
option(CH32_WIRE_TIMING "Capture 53 RVSWD edges for each clock in SRAM" OFF)
if(CH32_WIRE_TIMING)
    target_compile_definitions(probex PRIVATE CH32_WIRE_TIMING=1)
endif()

# Optional SRAM installer. The IAP ELF checker preserves the address of every page.
add_executable(install_iap EXCLUDE_FROM_ALL ${port}/install/main.c ${port}/iap/storage.c
    ${sdk}/Startup/startup_ch32v30x_D8C.S ${sdk}/Peripheral/src/ch32v30x_flash.c)
add_dependencies(install_iap iap)
set_target_properties(install_iap PROPERTIES SUFFIX ".elf" LINK_DEPENDS "${port}/install/sram.ld")
target_include_directories(install_iap PRIVATE ${gen} ${port}/iap ${sdk}/Core ${sdk}/Debug
    ${sdk}/Peripheral/inc ${example})
target_compile_options(install_iap PRIVATE ${arch} -Os -g -ffunction-sections -fdata-sections)
target_link_options(install_iap PRIVATE ${arch} -nostartfiles -T${port}/install/sram.ld
    -Wl,--gc-sections,-Map=install_iap.map)
foreach(target iap probex)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_ch32_layout.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/ch32_iap.py")
endforeach()
