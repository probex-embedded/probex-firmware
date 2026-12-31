# SPDX-License-Identifier: BSD-3-Clause
"""Check Lite scan images and references in the final linked ELF."""
import bisect
import collections
from pathlib import Path
import re
import struct
import subprocess
import sys


def dump(*args):
    return subprocess.check_output([sys.argv[1], *args, sys.argv[2]], text=True).splitlines()


functions = collections.defaultdict(list)
for line in dump('-t'):
    fields = line.split()
    if len(fields) >= 6 and fields[2] == 'F':
        addr, section, name = int(fields[0], 16), fields[3], fields[-1]
        functions[section].append((addr, name))

sections = {}
for line in dump('-h'):
    fields = line.split()
    if fields and fields[0].isdigit():
        sections[fields[1]] = tuple(int(x, 16) for x in fields[2:6])
# J103 lacks a complete SPI bus. Check the public tunnel, not the SPI
# peripherals used by the MCU for its own Flash.
if any(name == 'tunnel_spi_handle' for symbols in functions.values() for _, name in symbols):
    sys.exit("akaLink Lite must not expose the external SPI tunnel on J103")

bases = {name: vma for name, (_, vma, _, _) in sections.items()}

# Registration code can itself be in Flash. Check callback destinations
# independently of relocations originating in resident sections.
resident = {name for _, name in functions['.fast']}
required = set("""
    vendor_in_callback vendor_out_callback jtag_fgpio_execute
    hslink_timed_dmi jtag_dmi_data jtag_dmi_status jtag_dmi_burst
    jtag_periodic_fixed_word jtag_periodic_batch
    jtag_paced_poll jtag_paced_stream_ready jtag_paced_stream_take
    probex_board_cjtag_d25_shift_scheduled
    batch_word batch_check_status mem_ap_read_words mem_ap_write_words dap_word_checked
    hslink_swd_read_words_scheduled
    hslink_swd_batch_read_ack hslink_swd_batch_read_data
    probex_wch_rvswd_run probex_wch_sdi_frame
""".split())
for protocol, names in {
    'arm_swd': {'probex_swd_mem_ap_burst', 'probex_swd_exchange'},
    'cjtag': {'cjtag_dmi_scan_status', 'cjtag_dmi_scan_data'},
}.items():
    missing = names - {name for _, name in functions['.wire_' + protocol]}
    if missing:
        sys.exit(f"Missing {protocol} callbacks: {sorted(missing)}")
if required - resident:
    sys.exit(f"Missing ILM callbacks: {sorted(required - resident)}")

# objdump -r prints the same name for local copies of e.g. usb_memcpy
# in unrelated translation units. Follow each ELF32 relocation's symbol
# index instead. The section index also disambiguates equal overlay VMAs.
def xip_references(data, resident_sections):
    if data[:6] != b'\x7fELF\x01\x01' or struct.unpack_from('<HH', data, 16) != (2, 243):
        sys.exit("Expected a little-endian RISC-V ELF32 executable")

    # ELF32 Ehdr and Shdr offsets from the System V ABI. Only the final
    # RV32 ELF is supported here. No dependency on a host ELF package.
    header_offset, = struct.unpack_from('<I', data, 32)
    header_size, count, names_index = struct.unpack_from('<HHH', data, 46)
    section_header = struct.Struct('<10I')
    symbol = struct.Struct('<IIIBBH')
    relocation = struct.Struct('<IIi')
    if header_size != section_header.size or not count:
        sys.exit("Unsupported ELF section table")
    Section = collections.namedtuple(
        'Section', 'name kind flags addr offset size link info align entsize')
    headers = [Section._make(section_header.unpack_from(data, header_offset + i * header_size))
               for i in range(count)]

    def string_at(table_index, offset):
        start = headers[table_index].offset + offset
        return data[start:data.index(b'\0', start)].decode('utf-8')

    for rel in headers:
        if rel.kind != 4:  # SHT_RELA, emitted by --emit-relocs
            continue
        # sh_info names the relocated section, sh_link its symbol table.
        section = string_at(names_index, headers[rel.info].name)
        if section not in resident_sections:
            continue
        symtab = headers[rel.link]
        if (symtab.kind != 2 or symtab.entsize != symbol.size or
                rel.entsize != relocation.size or rel.size % rel.entsize):
            sys.exit(f"Invalid symbol or relocation table for {section}")

        for offset in range(rel.offset, rel.offset + rel.size, rel.entsize):
            address, info, _ = relocation.unpack_from(data, offset)
            index, reloc_type = info >> 8, info & 0xff
            if reloc_type == 0:  # R_RISCV_NONE
                continue
            if index >= symtab.size // symtab.entsize:
                sys.exit(f"Invalid relocation symbol in {section}")
            name, value, _, flags, _, target = symbol.unpack_from(
                data, symtab.offset + index * symtab.entsize)
            if (flags & 0xf) != 2 or not target or target >= count:  # STT_FUNC
                continue
            destination = headers[target]
            if destination.addr < 0x80000000:
                continue
            if not destination.addr <= value < destination.addr + destination.size:
                sys.exit(f"Function outside its section in {section}")
            # In an executable r_offset already contains the full VMA.
            yield section, address, reloc_type == 1, string_at(symtab.link, name)  # R_RISCV_32


elf = Path(sys.argv[2])
data = elf.read_bytes()
callers = {section: sorted(symbols) for section, symbols in functions.items()
           if section in ('.vectors', '.fast') or section.startswith(('.scan_', '.wire_'))}
edges = set()
for section, address, is_pointer, target in xip_references(data, callers):
    symbols = callers[section]
    index = bisect.bisect_right(symbols, (address, '~')) - 1
    if not is_pointer and index < 0:
        sys.exit(f"Unresolved caller at {section} {address:#x}")
    caller = 'table' if is_pointer else symbols[index][1]
    edges.add((caller, target))

# Keep the review at caller/callee granularity. A new caller of a cold routine
# must be reviewed even if another caller already uses it during setup.
allowed = set()
for line in Path(__file__).with_name("lite_ilm_boundaries.txt").read_text().splitlines():
    if line and not line.startswith("#"):
        caller, *targets = line.split()
        allowed.update((caller, target) for target in targets)
if not edges or not any(c == 'table' for c, _ in edges):
    sys.exit("Missing Lite relocation records (link with --emit-relocs)")
for caller, target in sorted(edges - allowed):
    print(f"Unexpected XIP reference: {caller} -> {target}")
if edges - allowed:
    sys.exit(1)

images = {s for s in functions if s.startswith('.scan_')}
if len(images) != 27 or len({bases[s] for s in images}) != 1:
    sys.exit("Expected 27 rate images sharing a slot")
for section in images:
    for _, name in functions[section]:
        if name.startswith('hslink_'):
            mhz = int(re.search(r'_(\d+)', name)[1])
            protocol = 'swd' if name.startswith('hslink_swd_') else 'jtag'
            expected = f'.scan_arm_{protocol}_{(180 + mhz - 1) // mhz}'
        else:
            prefix = 'cjtag' if name.startswith('shift_') else 'wch_rvswd'
            expected = f'.scan_{prefix}_{name.split("_")[-1]}'
        if section != expected:
            sys.exit(f"{name} in {section}, expected {expected}")

wire = {s for s in functions if s.startswith('.wire_')}
if len(wire) != 5 or len({bases[s] for s in wire}) != 1:
    sys.exit("Expected five interface images sharing a slot")
if min(bases[s] for s in wire) < max(bases[s] + sections[s][0] for s in images):
    sys.exit("Interface slot overlaps the rate slot")
images.update(wire)

# Check the actual load bytes, including every rate image.
binary = elf.with_suffix('.bin').read_bytes()
base = bases.get('.nor_cfg_option', bases['.start'])
fast_end = bases['.fast'] + sections['.fast'][0]
end = fast_end
for name in images | {'.fast', '.vectors', '.data', '.text', '.start'}:
    size, vma, lma, offset = sections[name]
    start = lma - base
    if binary[start:start + size] != data[offset:offset + size]:
        sys.exit(f"BIN load mismatch in {name}")
    if name in images:
        if vma < fast_end or vma % 32:
            sys.exit(f"Misaligned or overlapping scan slot in {name}")
        end = max(end, vma + size)
end = (end + 7) & ~7  # Match __scan_ilm_end in flash_xip.ld.
if end > 0x20000:
    sys.exit("Lite scan images exceed ILM capacity")
print(f"Lite ILM verified: {len(images)} images, {0x20000-end} bytes free, "
      f"{len(edges)} reviewed XIP references")
