# SPDX-License-Identifier: BSD-3-Clause
cmake_minimum_required(VERSION 3.13)
project(l103 C ASM)
set(L103_EXAM "" CACHE PATH "CH32L103EVT/EVT/EXAM")
set(sdk ${L103_EXAM}/SRC)
set(example ${L103_EXAM}/USART/USART_Interrupt/User)
set(arch -march=rv32imac_zicsr_zifencei -mabi=ilp32)
add_executable(l103.elf main.c ${sdk}/Startup/startup_ch32l103.S
    ${example}/system_ch32l103.c
    ${sdk}/Peripheral/src/ch32l103_rcc.c
    ${sdk}/Peripheral/src/ch32l103_gpio.c
    ${sdk}/Peripheral/src/ch32l103_usart.c)
target_include_directories(l103.elf PRIVATE ${sdk}/Core ${sdk}/Peripheral/inc ${sdk}/Debug ${example})
target_compile_options(l103.elf PRIVATE ${arch} -Os -g -msmall-data-limit=0 -ffunction-sections -fdata-sections)
set(ld ${sdk}/Ld/Link.ld)
set_target_properties(l103.elf PROPERTIES LINK_DEPENDS "${ld}")
target_link_options(l103.elf PRIVATE ${arch} -nostartfiles -T${ld} -Wl,--gc-sections,--undefined=signature,--undefined=version,--undefined=scratch,-Map=l103.map)
add_custom_command(TARGET l103.elf POST_BUILD COMMAND ${CMAKE_OBJCOPY} -O binary l103.elf l103.bin)
