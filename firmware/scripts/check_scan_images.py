#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Verify the single-core FGPIO boards' actual loader table, scan kernels and BIN."""
from pathlib import Path
import struct
import subprocess
import sys


def required_images(board):
    # Use the public MHz rates independently of the linker's half-period
    # lists. A missing kernel must fail even if the section is nonempty.
    images = {}
    if board == 'probex_ob':
        for mhz in (8, 10, 12, 15, 18, 20, 25, 30):
            half = (180 + mhz // 2) // mhz
            images['arm_jtag', half] = {f'probex_ob_jtag_{mhz}', f'probex_ob_dmi_{mhz}'}
        images['arm_jtag', 7].add('probex_ob_dmi_burst_25')
        for half in (7, 9, 10, 12, 15, 18, 20, 23, 30, 36):
            images['cjtag', half] = {f'cjtag_raw_clock_{half}'}
        for mhz in (12, 15, 18, 20, 25):
            images['cjtag', 180 // mhz].add(f'probex_board_cjtag_d25_shift_{mhz}mhz')
        return images
    if board in ('hpm5300evk', 'hpm5301evklite'):
        fast = (6, 7, 9, 10, 12, 15, 18, 20, 23)
        for half in fast:
            images['arm_swd', half] = {f'fgpio_swd_rx_{half}', f'fgpio_swd_tx_{half}'}
        for half in (*fast, 30, 36, 45):
            images['arm_jtag', half] = {f'fgpio_raw_jtag_shift_{half}'}
        for half in (*fast, 30, 36):
            images['cjtag', half] = {f'cjtag_raw_clock_{half}'}
        for half in (8, 9, 10, 12, 15, 18, 20, 23, 30, 36, 45, 60):
            images['wch_rvswd', half] = {f'fgpio_rvswd_tx_{half}', f'fgpio_rvswd_rx_{half}'}
        return images
    lite = board == 'akalink_lite'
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

    images = required_images(board)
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
            if not any(n.split('.')[0] == name and v[0] == section for n, v in symbols.items()):
                sys.exit(f'Missing or misplaced {name} in {section}')
            if protocol.startswith('arm_') and not board.startswith('hpm53') and symbols[name][1] % 32:
                sys.exit(f'Unaligned scan entry {name}')
    if remaining:
        sys.exit(f'Unexpected scan images {remaining}')
    # Verify the final linked locations, including local compiler clones.
    # Commands may be inlined away, but never silently consume resident ILM.
    def require_location(name, expected, optional=False):
        locations = {v[0] for n, v in symbols.items() if n.split('.')[0] == name}
        if locations != {expected} and (locations or not optional):
            sys.exit(f'{name}: expected {expected}, got {sorted(locations)}')

    for name in ('paced_timer_event', 'jtag_paced_poll', 'jtag_paced_stream_ready',
                 'jtag_paced_stream_take', 'probex_usb_poll_locked'):
        require_location(name, '.fast')
    require_location('paced_execute_tick', '.fast', optional=True)
    for name in ('tunnel_jtag_handle', 'tunnel_spi_handle', 'tunnel_riscv_debug_handle',
                 'trv_handle_memory', 'trv_handle_memory_write_stream',
                 'riscv_debug_read_memory_progbuf', 'riscv_debug_write_memory_progbuf'):
        require_location(name, '.text', optional=True)
    for name in ('cjtag_dmi_scan_data', 'cjtag_dmi_scan_status'):
        require_location(name, '.wire_cjtag')
    if board == 'probex_ob' or board.startswith('hpm53'):
        for name in ('cjtag_continuous_scan_data', 'cjtag_continuous_scan_status'):
            require_location(name, '.fast')
    if board != 'probex_ob':
        require_location('capture_tick', '.fast')

    if board == 'probex_ob':
        wire = {'arm_jtag': ('jtag_scheduled',),
                'cjtag': ('cjtag_shift', 'probex_board_cjtag_d25_shift_scheduled')}
    else:
        wire = {'wch_sdi': ('fgpio_sdi_frame',), 'wch_rvswd': ('fgpio_rvswd_clock_short_frame',)}
        if board in ('hslink_pro', 'akalink_lite'):
            wire.update(arm_swd=('swd_scheduled', 'swd_wire_phase', 'probex_swd_mem_ap_burst', 'probex_swd_exchange'),
                        arm_jtag=('jtag_timed_bits', 'jtag_dr_frame', 'jtag_fgpio_deadline'),
                        cjtag=('shift_scheduled', 'hslink_cjtag_timed_bits_locked', 'cjtag_shift'))
            for name in ('hslink_swd_read_words_scheduled', 'jtag_dmi_burst',
                         'jtag_periodic_fixed_word', 'jtag_periodic_batch', 'hslink_dmi_burst'):
                require_location(name, '.fast')
        else:
            wire.update(arm_swd=('fgpio_swd_phase', 'fgpio_swd_fast_phase', 'fgpio_clocked_run'),
                        arm_jtag=('fgpio_jtag_execute_deadline', 'fgpio_lite_jtag_dmi_scan'),
                        cjtag=('cjtag_shift', 'cjtag_raw_deadline', 'probex_board_cjtag_d25_shift_scheduled'))
    actual = {s for s, v in sections.items() if s.startswith('.wire_') and v[0]}
    if actual != {'.wire_' + name for name in wire}:
        sys.exit(f'Unexpected interface images {actual}')
    wire_slot = (slot + max(v[0] for k, v in sections.items() if k.startswith('.scan_')) + 31) & ~31
    section, addr, size = symbols['wire_images']
    _, vma, _, offset = sections[section]
    pos = offset + addr - vma
    entries = list(struct.iter_unpack('<2I', data[pos:pos + size]))
    if len(entries) != len(profiles):
        sys.exit('Wrong wire table size')
    for protocol, entry in zip(profiles, entries):
        if protocol not in wire:
            if entry != (0, 0):
                sys.exit(f'Unexpected loader entry for {protocol}')
            continue
        section = '.wire_' + protocol
        size, vma, lma, offset = sections[section]
        if not size or vma != wire_slot or lma != previous_end or entry != (lma, lma + size):
            sys.exit(f'Invalid interface slot or load range for {section}')
        start = lma - base
        if start < 0 or binary[start:start + size] != data[offset:offset + size]:
            sys.exit(f'BIN load mismatch in {section}')
        previous_end = lma + size
        for name in wire[protocol]:
            if not any(n.split('.')[0] == name and v[0] == section for n, v in symbols.items()):
                sys.exit(f'Missing or misplaced {name} in {section}')
    print(f'{board} scan loader verified, {len(images)} rates at {slot:#x}, {len(wire)} interfaces at {wire_slot:#x}')


if __name__ == '__main__':
    verify(sys.argv[1], Path(sys.argv[2]), sys.argv[3])
