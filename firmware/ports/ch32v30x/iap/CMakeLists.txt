# SPDX-License-Identifier: BSD-3-Clause
cmake_minimum_required(VERSION 3.13)

set(iap_dir "${CMAKE_CURRENT_LIST_DIR}")
set(port "${CMAKE_CURRENT_LIST_DIR}/..")
set(fw_dir "${CMAKE_CURRENT_LIST_DIR}/../../..")

if(NOT DEFINED PROBEX_VERSION)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${fw_dir}/VERSION")
    file(STRINGS "${fw_dir}/VERSION" PROBEX_VERSION LIMIT_COUNT 1)
endif()

project(ch32v317_iap VERSION ${PROBEX_VERSION} LANGUAGES C ASM)

set(gen "${CMAKE_CURRENT_BINARY_DIR}/generated")
include("${port}/sdk.cmake")
include("${port}/layout.cmake")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_file(CH32_HOST_LZ4 NAMES liblz4.dylib liblz4.so.1 liblz4.so liblz4.dll lz4.dll
    PATHS /opt/homebrew/lib /usr/local/lib /usr/lib /lib
    PATH_SUFFIXES x86_64-linux-gnu aarch64-linux-gnu
    NO_CMAKE_FIND_ROOT_PATH REQUIRED)

set(bl_arch -march=rv32imac_zicsr_zifencei -mabi=ilp32)
set(bl_opt -Oz -flto -msave-restore -fno-tree-switch-conversion -fno-jump-tables)

add_executable(iap_ram
    ${iap_dir}/startup.S
    ${iap_dir}/system.c
    ${iap_dir}/main.c
    ${iap_dir}/transfer.c
    ${iap_dir}/storage.c
    ${port}/platform.c
    ${sdk}/Peripheral/src/ch32v30x_gpio.c
    ${sdk}/Peripheral/src/ch32v30x_flash.c
    ${sdk}/Peripheral/src/ch32v30x_rcc.c
    ${sdk}/Peripheral/src/ch32v30x_usart.c
    ${usb}/core/usbd_core.c
    ${usb_dcd})

set(ram_ld "${CMAKE_CURRENT_BINARY_DIR}/iap_ram.ld")
configure_file(${iap_dir}/ram.ld.in ${ram_ld} @ONLY)
set_target_properties(iap_ram PROPERTIES SUFFIX ".elf" LINK_DEPENDS "${ram_ld}")
target_compile_options(iap_ram PRIVATE ${bl_arch} -std=gnu11 ${bl_opt} -g -ffunction-sections -fdata-sections)
target_link_options(iap_ram PRIVATE ${bl_arch} ${bl_opt} --specs=nano.specs -nostartfiles
    -T${ram_ld} -Wl,--gc-sections,-Map=iap_ram.map
    -Wl,--wrap=SystemInit,--wrap=usbd_get_port_speed)
target_include_directories(iap_ram PRIVATE ${iap_dir} ${port} ${gen}
    ${usb}/common ${usb}/core ${usb}/osal ${usb}/port/ch32/ch32hs
    ${sdk}/Core ${sdk}/Peripheral/inc)
target_compile_definitions(iap_ram PRIVATE CH32V30x_D8C USB_NUM_BIDIR_ENDPOINTS=6
    CONFIG_USBDEV_EP0_INDATA_NO_COPY)

set(encoder "${fw_dir}/scripts/ch32_lz4.py")
add_custom_command(OUTPUT ${gen}/iap_lz4.inc BYPRODUCTS iap_ram.bin
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:iap_ram> iap_ram.bin
    COMMAND ${Python3_EXECUTABLE} ${encoder} iap_ram.bin ${gen}/iap_lz4.inc ${CH32_HOST_LZ4}
    DEPENDS iap_ram ${encoder} ${CH32_HOST_LZ4} VERBATIM)

add_executable(iap ${iap_dir}/reset.c ${gen}/iap_lz4.inc)
configure_file(${iap_dir}/reset.ld.in iap.ld @ONLY)
set_target_properties(iap PROPERTIES SUFFIX ".elf" LINK_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/iap.ld")
target_include_directories(iap PRIVATE ${port} ${gen} ${sdk}/Core ${sdk}/Peripheral/inc)
target_compile_definitions(iap PRIVATE CH32V30x_D8C)
target_compile_options(iap PRIVATE ${bl_arch} -Oz -ffreestanding -mno-relax -fomit-frame-pointer)
target_link_options(iap PRIVATE ${bl_arch} -nostdlib -Tiap.ld -Wl,-Map=iap.map)

add_custom_command(TARGET iap POST_BUILD BYPRODUCTS iap.hex
    COMMAND ${CMAKE_SIZE} $<TARGET_FILE:iap>
    COMMAND ${CMAKE_OBJCOPY} -O ihex $<TARGET_FILE:iap> iap.hex)
add_custom_command(TARGET iap POST_BUILD BYPRODUCTS generated/iap_pages.inc
    COMMAND ${Python3_EXECUTABLE} ${fw_dir}/scripts/check_ch32_layout.py
            iap ${limit} ${PROJECT_VERSION} ${CMAKE_OBJDUMP} ${CH32_HOST_LZ4})
set_property(TARGET iap APPEND PROPERTY LINK_DEPENDS
    "${fw_dir}/scripts/check_ch32_layout.py"
    "${fw_dir}/scripts/ch32_iap.py")

# Optional SRAM installer. The IAP ELF checker preserves the address of every page.
set(install_arch -march=rv32imafc_zicsr_zifencei -mabi=ilp32f)
add_executable(install_iap EXCLUDE_FROM_ALL ${port}/install/main.c ${iap_dir}/storage.c
    ${iap_dir}/startup.S ${sdk}/Peripheral/src/ch32v30x_flash.c)
add_dependencies(install_iap iap)
set_target_properties(install_iap PROPERTIES SUFFIX ".elf" LINK_DEPENDS "${port}/install/sram.ld")
target_include_directories(install_iap PRIVATE ${port} ${gen} ${iap_dir} ${sdk}/Core
    ${sdk}/Peripheral/inc)
target_compile_definitions(install_iap PRIVATE CH32V30x_D8C)
target_compile_options(install_iap PRIVATE ${install_arch} -Os -g -ffunction-sections -fdata-sections)
target_link_options(install_iap PRIVATE ${install_arch} -nostartfiles -T${port}/install/sram.ld
    -Wl,--gc-sections,-Map=install_iap.map)
