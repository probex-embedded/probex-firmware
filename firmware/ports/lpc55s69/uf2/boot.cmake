# SPDX-License-Identifier: BSD-3-Clause
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(boot_dir "${CMAKE_CURRENT_LIST_DIR}")
set(boot_sources ${boot_dir}/boot.c ${boot_dir}/update.c ${boot_dir}/fat.c)
set_source_files_properties(${boot_sources} PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror")
add_executable(pa6-boot ${boot_sources} ports/lpc55s69/pal.c ports/lpc55s69/usb_dc.c
    ${device}/gcc/startup_LPC55S69_cm33_core0.S ${device}/system_LPC55S69_cm33_core0.c
    ${device}/drivers/fsl_clock.c ${device}/drivers/fsl_reset.c ${device}/drivers/fsl_power.c
    ${clocks}/clock_config.c ${drivers}/common/fsl_common.c ${drivers}/common/fsl_common_arm.c
    ${drivers}/iap1/fsl_iap.c ${usb}/core/usbd_core.c ${usb}/class/msc/usbd_msc.c)
target_include_directories(pa6-boot PRIVATE ${PROBEX_CORE_INCLUDE_DIRS} ports/lpc55s69)
target_include_directories(pa6-boot SYSTEM PRIVATE
    ${device} ${device}/drivers ${clocks} ${CMSIS_DIR}/CMSIS/Core/Include
    ${drivers}/common ${drivers}/iap1 ${drivers}/wwdt
    ${usb}/core ${usb}/common ${usb}/osal ${usb}/class/msc)
target_compile_definitions(pa6-boot PRIVATE CPU_LPC55S69JBD64_cm33_core0 __START=main
    __STARTUP_CLEAR_BSS PA6_LOADER NDEBUG PROBEX_USB_PORT_CONFIG_HEADER="probex_usb_port_config.h")
target_compile_options(pa6-boot PRIVATE ${arch} -Os -ffunction-sections -fdata-sections)
target_link_options(pa6-boot PRIVATE ${arch} -nostartfiles --specs=nano.specs --specs=nosys.specs
    -Wl,--gc-sections,--print-memory-usage,-Map=pa6-boot.map
    -Wl,--defsym=__stack_size__=16384,--defsym=__use_shmem__=1 -T${boot_linker})
set_target_properties(pa6-boot PROPERTIES SUFFIX ".elf" LINK_DEPENDS "${boot_linker}")
add_custom_target(pa6-uf2 ALL
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:pa6-boot> pa6-boot.bin
    COMMAND ${Python3_EXECUTABLE} ${boot_dir}/pa6_uf2.py pack pa6-boot.bin probex-mcu-link-pa6.bin
    DEPENDS probex pa6-boot ${boot_dir}/pa6_uf2.py
    BYPRODUCTS pa6-boot.bin pa6-factory.bin pa6-app.uf2
    VERBATIM)
