/* SPDX-License-Identifier: BSD-3-Clause */
ENTRY(_start)
MEMORY { SRAM (rwx) : ORIGIN = 0x20000000, LENGTH = 32K }
SECTIONS {
 .init : { KEEP(*(.init)) . = ALIGN(64); KEEP(*(.vector)) } > SRAM
 .text : { *(.text*) KEEP(*(.rodata* .srodata*)) . = ALIGN(4); } > SRAM
 .data : {
   _data_vma = .;
   __global_pointer$ = . + 0x800;
   *(.data* .sdata*) . = ALIGN(4);
   _edata = .;
 } > SRAM
 _data_lma = _data_vma;
 .bss (NOLOAD) : {
   _sbss = .;
   KEEP(*(.bss* .sbss* COMMON))
   . = ALIGN(4);
   _ebss = .;
 } > SRAM
 .stack (NOLOAD) : { . = ALIGN(16); . += 2048; _eusrstack = .; } > SRAM
}
