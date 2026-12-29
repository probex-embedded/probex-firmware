#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Verify the compact boards' actual loader table, scan kernels and BIN."""
from pathlib import Path
import struct
import subprocess
import sys


def required_images(lite):
    # Use the public MHz rates independently of the linker's half-period
    # lists. A missing kernel must fail even if the section is nonempty.
    images = {}
    for mhz in (8, 10, 12, 15, 18, 20, 30):
        half = (180 + mhz - 1) // mhz
        kernels = {f'hslink_swd_read_words_{mhz}'}
        if mhz != 8:
            kernels.update((f'hslink_swd_tx_{mhz}', f'hslink_swd_rx_{mhz}'))
        if lite or mhz != 8:
            kernels.add(f'hslink_swd_write_words_{mhz}')
        if mhz == 20:
            kernels.add('hslink_swd_timed_read_20')
        if mhz == 30:
            kernels.add('hslink_swd_rx_data_30')
        images['arm_swd', half] = kernels

        if lite or mhz in (10, 15, 20, 30):
            kernels = {f'hslink_jtag_dmi_{mhz}',
                       'hslink_jtag_masks_30' if mhz == 30 else f'hslink_jtag_{mhz}'}
            for width in (35, 36):
                kernels.add(f'hslink_arm_jtag_{mhz}_{width}')
                if lite or mhz != 30:
                    kernels.add(f'hslink_arm_drw_{mhz}_{width}')
            images['arm_jtag', half] = kernels

    for mhz in (8, 9, 10, 12, 15, 18, 20, 25, 30):
        half = (180 + mhz // 2) // mhz
        images['cjtag', half] = {f'shift_{half}'}
    for half in (36, 18, 12, 9):
        images['wch_rvswd', half] = {
            f'fgpio_rvswd_tx_{half}', f'fgpio_rvswd_payload_tx_{half}', f'fgpio_rvswd_rx_{half}',
            'fgpio_rvswd_narrow_rx_next_fall_9' if half == 9 else f'fgpio_rvswd_narrow_rx_{half}',
        }
    images['wch_sdi', 0] = {'fgpio_sdi_frame'}
    return images


def verify(tool, elf, board):
    def dump(option):
        return subprocess.check_output([tool, option, elf], text=True).splitlines()

    sections = {}
    for line in dump('-h'):
        fields = line.split()
        if fields and fields[0].isdigit():
            sections[fields[1]] = tuple(int(x, 16) for x in fields[2:6])

    symbols = {}
    for line in dump('-t'):
        fields = line.split()
        if len(fields) >= 6 and fields[2] in ('F', 'O'):
            symbols[fields[-1]] = fields[3], int(fields[0], 16), int(fields[4], 16)

    data = elf.read_bytes()
    binary = elf.with_suffix('.bin').read_bytes()
    base = sections.get('.nor_cfg_option', sections['.start'])[1]
    length, start, _, _ = sections['.fast']
    slot = (start + length + 31) & ~31
    # Each RV32 entry contains a profile, half-period and two Flash pointers.
    # Comparing just the VMA would miss a swap between two same-address images.
    profiles = ('arm_swd', 'arm_jtag', 'riscv', 'cjtag', 'wch_sdi', 'wch_rvswd')
    section, addr, size = symbols['images']
    _, vma, _, offset = sections[section]
    pos = offset + addr - vma
    table = {}
    for profile, half, first, last in struct.iter_unpack('<4I', data[pos:pos + size]):
        key = profiles[profile], half
        if key in table:
            sys.exit(f'Duplicate scan image {key}')
        table[key] = first, last

    images = required_images(board == 'akalink_lite')
    expected = set(images) | {(name, 0) for name in profiles}
    if set(table) != expected:
        sys.exit(f'Unexpected or missing loader keys {set(table) ^ expected}')
    for key in expected - set(images):
        if table[key][0] != table[key][1]:
            sys.exit(f'Resident path {key} would overwrite the scan slot')

    remaining = {s for s, info in sections.items() if s.startswith('.scan_') and info[0]}
    previous_end = None
    for key, kernels in sorted(images.items(), key=lambda item: table[item[0]]):
        protocol, half = key
        section = f'.scan_{protocol}_{half}' if half else f'.scan_{protocol}'
        if section not in remaining:
            sys.exit(f"Missing or empty scan image {section}")
        remaining.remove(section)
        size, vma, lma, offset = sections[section]
        if vma != slot or table[key] != (lma, lma + size):
            sys.exit(f'Incorrect slot or Flash range for {section}')
        if previous_end is not None and previous_end != lma:
            sys.exit(f'Overlapping or non-contiguous scan image at {section}')
        previous_end = lma + size
        start = lma - base
        if start < 0 or binary[start:start + size] != data[offset:offset+size]:
            sys.exit(f'BIN load mismatch in {section}')
        for name in kernels:
            if name not in symbols or symbols[name][0] != section:
                sys.exit(f'Missing or misplaced {name} in {section}')
            if protocol.startswith('arm_') and symbols[name][1] % 32:
                sys.exit(f'Unaligned scan entry {name}')
    if remaining:
        sys.exit(f'Unexpected scan images {remaining}')
    for name in ('shift_scheduled', 'swd_scheduled', 'hslink_swd_read_words_scheduled',
                 'swd_wire_phase', 'jtag_timed_bits', 'fgpio_rvswd_clock_short_frame'):
        if name not in symbols or symbols[name][0] != '.fast':
            sys.exit(f'Missing resident scan callback {name}')
    print(f'{board} scan loader verified, {len(images)} images at {slot:#x}')


if __name__ == '__main__':
    verify(sys.argv[1], Path(sys.argv[2]), sys.argv[3])
