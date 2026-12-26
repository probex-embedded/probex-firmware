# SPDX-License-Identifier: BSD-3-Clause
"""Run the linked HPM5301 Boot decision with simulated GPIO and retention registers.

Requires pyelftools and Unicorn 2.1.4. Pass the Boot ELF and packed BIN.
"""
from itertools import product
from pathlib import Path
from struct import pack, unpack
import sys

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_RISCV, UC_MODE_RISCV32, UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE
from unicorn.riscv_const import UC_RISCV_REG_SP, UC_RISCV_REG_RA, UC_RISCV_REG_PC, UC_RISCV_REG_X0


with open(sys.argv[1], 'rb') as stream:
    symbols = {s.name: s['st_value'] for s in ELFFile(stream).get_section_by_name('.symtab').iter_symbols()}
image = Path(sys.argv[2]).read_bytes()
# TinyUF2 exposes MSC and HID. The SDK's dfu_init hook is not a USB DFU interface.
for speed in ("fs", "hs"):
    offset = symbols[f"desc_{speed}_configuration"] - 0x80000000
    assert image[offset:offset+2] == bytes((9, 2))
    end = offset + int.from_bytes(image[offset+2:offset+4], "little")
    classes = []
    while offset < end:
        assert image[offset] >= 2
        if image[offset + 1] == 4:
            classes.append(image[offset + 5])
        offset += image[offset]
    assert offset == end and classes == [8, 3]
skip = {symbols[n] for n in ('board_init_usb_dp_dm_pins', 'board_init_clock', 'board_init_pmp',
                             'uf2_boot_init_usb')}
destinations = {symbols['uf2_board_dfu_init']: 'UF2', symbols['uf2_board_app_jump']: 'App'}
gpio = 0xf00d0000
retention = 0xf411402c


def intercept(cpu, pc, size, result):
    if pc in destinations:
        result.append(destinations[pc])
        cpu.emu_stop()
    elif pc in skip:
        cpu.reg_write(UC_RISCV_REG_PC, cpu.reg_read(UC_RISCV_REG_RA))
    else:
        # GCC emits Zbs bexti or Andes bfoz for the PA10 input bit.
        # Unicorn's base RV32 core supports neither single-bit extraction.
        op, = unpack('<I', cpu.mem_read(pc, 4))
        bexti = op & 0xfe00707f == 0x48005013
        bfoz_pa10 = op & 0xfff0707f == 0x28a0205b  # nds.bfoz rd, rs1, 10, 10
        if bexti or bfoz_pa10:
            src = cpu.reg_read(UC_RISCV_REG_X0 + ((op >> 15) & 31))
            cpu.reg_write(UC_RISCV_REG_X0 + ((op >> 7) & 31), (src >> ((op >> 20) & 31)) & 1)
            cpu.reg_write(UC_RISCV_REG_PC, pc + 4)


def check_gpio(cpu, access, address, size, value, data):
    # The only target-board GPIO used by Boot is PA10. Reject even transient
    # accesses to port B (straps and PB13), its pin mux or pad configuration.
    assert address in (gpio, gpio + 0x208, 0xf4040050, 0xf4040054), hex(address)


for lite, high, request, valid in product((True, False), repeat=4):
    emu = Uc(UC_ARCH_RISCV, UC_MODE_RISCV32)
    emu.mem_map(0x80000000, 0x100000)
    emu.mem_write(0x80000000, image)
    emu.mem_map(0x80000, 0x20000)
    emu.reg_write(UC_RISCV_REG_SP, 0x9ff00)
    for page in (gpio, 0xf00d8000, 0xf4040000, retention & ~4095):
        emu.mem_map(page, 4096)
    emu.mem_write(gpio + 0x10, pack('<I', 0x300 if lite else 0x100))
    emu.mem_write(gpio, pack('<I', 1 << 10 if high else 0))
    emu.mem_write(retention, pack('<I', 0x50585532 if request else 0))
    emu.mem_write(0x80020000, pack('<I', 0x0a4d5048 if valid else 0xffffffff))
    result = []
    for base in (gpio, 0xf00d8000, 0xf4040000):
        emu.hook_add(UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, check_gpio, begin=base, end=base + 4095)
    emu.hook_add(UC_HOOK_CODE, intercept, result)
    emu.emu_start(symbols['main'], 0, count=1000)
    expected = 'UF2' if high or request or not valid else 'App'
    assert result == [expected], (lite, high, request, valid, result)
    if not request:
        assert emu.mem_read(gpio + 0x208, 4) == pack('<I', 1 << 10)
print('16 Boot cases passed: Lite/Pro, PA10 high/low, software request, valid/invalid signature')
