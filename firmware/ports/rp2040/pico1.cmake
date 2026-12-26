# SPDX-License-Identifier: BSD-3-Clause
if(NOT PICO_SDK_PATH)
    set(PICO_SDK_PATH "$ENV{PICO_SDK_PATH}")
endif()
set(PICO_BOARD pico)
set(PICO_PLATFORM rp2040)
include("${PICO_SDK_PATH}/external/pico_sdk_import.cmake")
project(probex VERSION ${PROBEX_VERSION} LANGUAGES C CXX ASM)
pico_sdk_init()
include(cmake/probex_core.cmake)
set(PROBEX_CHERRYUSB_DIR "" CACHE PATH "CherryUSB checkout")
set(usb "${PROBEX_CHERRYUSB_DIR}")
if(NOT EXISTS "${usb}/port/rp2040/usb_dc_rp2040.c")
    message(FATAL_ERROR "Set PROBEX_CHERRYUSB_DIR to upstream CherryUSB with the RP device port")
endif()

# CherryUSB's stock completion routine acknowledges BUFF_STATUS before
# identifying the completed bank. Intercept only the vendor bits before W1C,
# and place the RP2040 USB IRQ handler in SRAM.
set(rp_dcd "${usb}/port/rp2040/usb_dc_rp2040.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${rp_dcd}")
file(READ "${rp_dcd}" dcd)
string(FIND "${dcd}" "usb_hw_clear->buf_status = bit;" ack_position)
string(FIND "${dcd}" "next_buffer_ptr += 1024" reservation)
if(ack_position LESS 0 OR reservation LESS 0)
    message(FATAL_ERROR "Check CherryUSB RP DPRAM layout and buffer completion hook")
endif()
string(REPLACE "usb_hw_clear->buf_status = bit;"
    "if (vendor_buffer_irq(bit)) { remaining_buffers &= ~bit; bit <<= 1u; continue; } usb_hw_clear->buf_status = bit;"
    dcd "${dcd}")
string(REPLACE "void USBD_IRQHandler(uint8_t busid)"
    "__attribute__((section(\".time_critical.rp_usb_irq\"))) void USBD_IRQHandler(uint8_t busid)"
    dcd "${dcd}")
string(REPLACE "void rp2040_usbd_irq(void)"
    "__attribute__((section(\".time_critical.rp_usb_irq\"))) void rp2040_usbd_irq(void)"
    dcd "${dcd}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/rp_dcd.inc" "${dcd}")

set(lite_profile pico1)
set(lite_profile_id 8)
execute_process(COMMAND git rev-parse --short HEAD WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                OUTPUT_VARIABLE lite_revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT lite_revision)
    set(lite_revision unknown)
endif()
string(TIMESTAMP lite_build_utc "%Y-%m-%dT%H:%M:%SZ" UTC)
set(TOOLCHAIN_VARIANT arm-none-eabi)
set(HPM_BUILD_TYPE flash_uf2)
set(lite_uf2_address 0x10000000)
set(probex_debug_scan_backend pio)
set(probex_build_jtag_max_hz 25000000)
set(probex_build_cjtag_max_hz 25000000)
configure_file(cmake/probex_build_info.h.in generated/probex_build_info.h @ONLY)

set(port_sources boards/pico1/board_profile.c boards/pico1/wire.c boards/pico1/cjtag.c boards/pico1/wch.c
    ports/rp2040/pal.c ports/rp2040/cdc.c src/protocol/tunnel_arm_native.c
    src/protocol/riscv/tunnel_rv32_native.c)
set_source_files_properties(${port_sources} PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror")
add_executable(probex ${PROBEX_CORE_C_SOURCES} ${PROBEX_PORTABLE_MEM_SOURCE}
    boards/common/swd_wire.c ${port_sources}
    ${usb}/core/usbd_core.c ${usb}/class/cdc/usbd_cdc_acm.c ports/rp2040/usb.c)
target_include_directories(probex PRIVATE ${PROBEX_CORE_INCLUDE_DIRS}
    boards/common ports/rp2040 ${CMAKE_CURRENT_BINARY_DIR}/generated
    ${usb}/port/rp2040 ${usb}/core ${usb}/common ${usb}/class/cdc ${usb}/osal)
math(EXPR probex_rvswd_clock_bitmap
     "(1<<0)|(1<<1)|(1<<2)|(1<<3)|(1<<4)|(1<<5)|(1<<6)|(1<<8)|(1<<9)|(1<<10)|(1<<12)|(1<<15)|(1<<18)|(1<<20)|(1<<25)"
     OUTPUT_FORMAT HEXADECIMAL)
target_compile_definitions(probex PRIVATE
    PROBEX_ENABLE_CJTAG=1 PROBEX_ENABLE_WCH=1 PROBEX_WCH_SDI_NATIVE_CLOCK=1 PROBEX_WCH_PIO=1 PROBEX_USE_SCAN_OVERLAY=0
    WCH_RVSWD_MAX_CLOCK_HZ=25000000U
    WCH_RVSWD_CLOCK_BITMAP=${probex_rvswd_clock_bitmap}U
    PROBEX_JTAG_UNALIGNED_BURST=1 PROBEX_SBA_REGION_INCREMENT=1
    PROBEX_ENABLE_ARM_NATIVE_DEBUG=1 PROBEX_ARM_MEM_PIPELINE=1
    PROBEX_ENABLE_RV32_NATIVE_DEBUG=1
    # The RP DCD delivers individual FS packets. Buffer a maximum frame
    # while the preceding command is still driving the debug port.
    PROBEX_USB_ARM_HANDOFF=1 PROBEX_USB_OUT_PACKET_BYTES=64U PROBER_USB_RX_QUEUE_BUFFER_COUNT=130U
    PROBEX_USB_PORT_CONFIG_HEADER="probex_usb_port_config.h" PICO_STACK_SIZE=12288)
target_link_libraries(probex PRIVATE pico_stdlib pico_unique_id hardware_pio hardware_watchdog)
option(PROBEX_PICO1_ARM_WORKER "Execute ARM commands on core 1" ON)
if(PROBEX_PICO1_ARM_WORKER)
    target_sources(probex PRIVATE ports/rp2040/arm_worker.c ports/rp2040/arm_stream.c)
    target_compile_definitions(probex PRIVATE PROBEX_ARM_WORKER=1 PICO_CORE1_STACK_SIZE=0)
    target_link_libraries(probex PRIVATE pico_multicore)
    set_source_files_properties(ports/rp2040/arm_worker.c ports/rp2040/arm_stream.c PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror")
endif()
add_custom_command(TARGET probex POST_BUILD
    COMMAND ${CMAKE_COMMAND} -DNM=${CMAKE_NM} -DELF=$<TARGET_FILE:probex>
            -DARM_WORKER=${PROBEX_PICO1_ARM_WORKER}
            -P "${CMAKE_CURRENT_LIST_DIR}/check_worker.cmake" VERBATIM)
pico_generate_pio_header(probex ${CMAKE_CURRENT_SOURCE_DIR}/boards/pico1/scan.pio)
pico_add_extra_outputs(probex)

# Keep cold protocol, target and USB logic size-optimized (-Os) to fit comfortably
# inside RP2040's 264 KiB SRAM under copy_to_ram, while keeping PIO wire/USB/worker
# hot paths at -O2.
set_source_files_properties(
    ${PROBEX_CORE_C_SOURCES}
    ${PROBEX_PORTABLE_MEM_SOURCE}
    src/protocol/tunnel_arm_native.c
    src/protocol/riscv/tunnel_rv32_native.c
    src/target/arm_dap.c
    src/target/arm_jtag.c
    src/target/debug_transport.c
    src/target/wch_rvswd.c
    src/target/wch_sdi.c
    src/jtag/jtag_gpio.c
    src/jtag/jtag_tap.c
    ${usb}/core/usbd_core.c
    ${usb}/class/cdc/usbd_cdc_acm.c
    ports/rp2040/pal.c
    PROPERTIES COMPILE_OPTIONS "-Os"
)
set_source_files_properties(
    boards/pico1/board_profile.c
    boards/pico1/wire.c
    boards/pico1/cjtag.c
    boards/pico1/wch.c
    boards/common/swd_wire.c
    ports/rp2040/cdc.c
    ports/rp2040/arm_worker.c
    ports/rp2040/arm_stream.c
    PROPERTIES COMPILE_OPTIONS "-O2;-Wall;-Wextra;-Werror"
)
set_source_files_properties(ports/rp2040/usb.c PROPERTIES COMPILE_OPTIONS "-O2")

# RP2040 has 264 KiB SRAM and 2 MiB QSPI Flash with a 16 KiB XIP cache.
# Run cold protocol parsers XIP from Flash and keep all real-time USB, wire,
# worker and stream hot paths in SRAM (.time_critical*). Reserve 12 KiB at the
# top of SCRATCH_Y for Core 0's stack while keeping 4 KiB SCRATCH_X and 248 KiB RAM.
pico_set_binary_type(probex default)
set(memmap "${PICO_SDK_PATH}/src/rp2_common/pico_crt0/rp2040/memmap_default.ld")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${memmap}")
file(READ "${memmap}" layout)
string(REPLACE "0x20000000, LENGTH = 256k" "0x20000000, LENGTH = 248k" layout "${layout}")
string(REPLACE "0x20040000, LENGTH = 4k" "0x2003E000, LENGTH = 4k" layout "${layout}")
string(REPLACE "0x20041000, LENGTH = 4k" "0x2003F000, LENGTH = 12k" layout "${layout}")
if(NOT layout MATCHES "LENGTH = 248k" OR NOT layout MATCHES "0x2003E000" OR NOT layout MATCHES "0x2003F000")
    message(FATAL_ERROR "Unexpected RP2040 memory layout. Use Pico SDK 2.2.0.")
endif()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/pico1.ld" "${layout}")
pico_set_linker_script(probex "${CMAKE_CURRENT_BINARY_DIR}/pico1.ld")
