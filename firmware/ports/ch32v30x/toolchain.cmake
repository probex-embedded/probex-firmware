# SPDX-License-Identifier: BSD-3-Clause
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR riscv32)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_C_COMPILER riscv32-wch-elf-gcc)
set(CMAKE_ASM_COMPILER riscv32-wch-elf-gcc)
find_program(CMAKE_SIZE riscv32-wch-elf-size REQUIRED)
