#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Check the HPM5300 XIP/UF2 capture entry points and pre-copy dependencies."""
from pathlib import Path
import re
import subprocess
import sys

HOT = {
    "trv_handle_stop_snapshot", "trv_handle_readv", "riscv_debug_stop_snapshot",
    "riscv_debug_readv", "rd_capture_registers", "rd_capture_command",
}
STARTUP = {"c_startup", "l1c_ic_enable", "l1c_dc_enable", "l1c_dc_invalidate_all"}


def verify(tool, elf):
    def dump(*args):
        return subprocess.check_output([tool, *args, elf], text=True).splitlines()

    fast = next(line.split() for line in dump("-h") if " .fast " in line)
    size, start, load = (int(x, 16) for x in fast[2:5])
    if not (0 < start < start + size <= 0x20000 and load >= 0x80000000):
        raise ValueError("unexpected .fast execution or load address")

    symbols = {}
    for line in dump("-t"):
        fields = line.split()
        if len(fields) >= 6 and fields[2] == "F":
            symbols[fields[-1]] = int(fields[0], 16)
    # Without a foreground poller, deferred SPI replies never complete.
    if "probex_spi_transfer_done" in symbols and "probex_spi_poll" not in symbols:
        raise ValueError("SPI transfer engine linked without probex_spi_poll")
    hot = HOT | {name for name in symbols if name.startswith((
        "__riscv_save_", "__riscv_restore_", "capture_spans", "execute_walk",
        "probex_usb_stop_reply", "probex_usb_latency_mark"))}
    # Both EVKs use GPTMR1 for RISC-V JTAG while GPTMR0 serves Arm.
    if "evk_board_common_init" in symbols:
        for irq in ("paced_timer0_irq", "paced_timer1_irq"):
            if not 0 <= symbols.get(irq, -1) < start:
                raise ValueError(f"{irq} missing from ILM vectors")
        hot.update(("lite_paced_dmi_25", "lite_paced_dmi_30", "lite_paced_dmi_slow",
                    "paced_timer_event", "jtag_paced_stream_ready", "jtag_paced_stream_take"))
    # Lite issues one APACC per timer interrupt. An XIP miss in either
    # wrapper can overrun the 5 us slot even with the scan kernel in ILM.
    if "arm_jtag_timer_read" in symbols and "hslink_debug_check_voltage" in symbols:
        hot.update(("arm_jtag_timer_read", "probex_arm_jtag_scan", "hslink_debug_check_voltage"))
    for name in hot:
        if not start <= symbols.get(name, -1) < start + size:
            raise ValueError(f"{name} missing or outside .fast")

    # The Pro tail is persistent, even when the largest scan image is loaded.
    # Check its execution range and the bytes actually shipped in the BIN.
    if "scan_overlay_init_resident_dap" in symbols:
        sections = {}
        for line in dump("-h"):
            fields = line.split()
            if fields and fields[0].isdigit():
                sections[fields[1]] = tuple(int(x, 16) for x in fields[2:6])
        length, address, source, offset = sections[".dap_ilm"]
        scan_end = max(vma + n for section, (n, vma, _, _) in sections.items()
                       if section.startswith((".scan_", ".wire_")) and n)
        if not length or address < scan_end or address + length > 0x20000 - 1024:
            raise ValueError("DAP tail overlaps scan images or the Pro reserve")
        for name in ("batch_word", "batch_check_status", "dap_word_checked",
                     "mem_ap_read_words", "mem_ap_write_words"):
            if not address <= symbols.get(name, -1) < address + length:
                raise ValueError(f"{name} missing or outside .dap_ilm")
        base = sections.get(".nor_cfg_option", sections[".start"])[2]
        image = Path(elf).with_suffix(".bin").read_bytes()
        if image[source - base:source - base + length] != Path(elf).read_bytes()[offset:offset + length]:
            raise ValueError("BIN load mismatch in .dap_ilm")

    # Startup runs before .fast has been copied. Follow direct calls and
    # tail calls, including AUIPC/JALR pairs resolved by objdump.
    pending = list(STARTUP)
    seen = set()
    while pending:
        name = pending.pop()
        if name in seen:
            continue
        seen.add(name)
        if symbols[name] < 0x80000000:
            raise ValueError(f"startup uses relocated function {name}")
        for line in dump("-d", f"--disassemble={name}"):
            dest = re.search(r"\b(?:j|jal|jalr|jr)\s.*?([0-9a-f]+) <([^+>]+)", line)
            if dest:
                address = int(dest[1], 16)
                if address < 0x80000000:
                    raise ValueError(f"pre-copy call from {name} to {dest[2]}")
                if dest[2] in symbols:
                    pending.append(dest[2])
    print(f"DM ILM verified, {len(hot)} hot symbols and {len(seen)} startup functions")


if __name__ == "__main__":
    verify(*sys.argv[1:])
