# SPDX-License-Identifier: BSD-3-Clause
"""Validate physical PT_LOAD ranges and generate the OTA manifest."""

import json
import re
import struct
import subprocess
import sys
from pathlib import Path
from elftools.elf.elffile import ELFFile
from ch32_iap import BASE, META, manifest


def check_reset(elf, objdump, library):
    from ch32_lz4 import decode

    # C runs before SDK startup. Reject compiler spills and gp-relative loads.
    code = subprocess.check_output(
        [objdump, "-d", "-j", ".reset", "iap.elf"], text=True
    )
    if re.search(r"\b(sp|gp|tp|ra)\b", code) or "fence.i" not in code:
        raise ValueError("unsafe pre-stack reset code")

    raw = Path("iap_ram.bin").read_bytes()
    if not 68 <= len(raw) <= 28 * 1024 or struct.unpack_from("<I", raw, 64)[0] != 0x20000000:
        raise ValueError("invalid SRAM image")
    block = elf.get_section_by_name(".lz4").data()
    if decode(block, len(raw), library) != raw:
        raise ValueError("LZ4 image mismatch")


def check(name, limit, version, objdump=None, library=None):
    if limit != META:
        raise ValueError("unexpected CH32 layout limit")
    app = name == "probex"
    lo, hi = (BASE, META) if app else (BASE - 8192, BASE)
    image = bytearray()
    pages = {}
    with open(name + ".elf", "rb") as f:
        elf = ELFFile(f)
        if not app:
            check_reset(elf, objdump, library)
        if elf.header.e_entry != (BASE if app else 0):
            raise ValueError("wrong entry")
        for s in elf.iter_segments():
            if s["p_type"] != "PT_LOAD":
                continue
            a = s["p_paddr"]
            v = s["p_vaddr"]
            if (
                v >= 0x20000000
                and v + s["p_memsz"] > 0x20000000 + (84 if app else 28) * 1024
            ):
                raise ValueError("SRAM overflow")
            if not s["p_filesz"]:
                continue
            if not (lo <= a and a + s["p_filesz"] <= hi):
                raise ValueError("load outside partition")
            if app:
                image.extend(bytes(a - BASE - len(image)))
                image.extend(s.data())
            else:
                for address, value in enumerate(s.data(), a):
                    page = address & ~4095
                    if page not in pages:
                        pages[page] = bytearray([255]) * 4096
                    pages[page][address - page] = value
    if not app:
        if BASE - 8192 not in pages:
            raise ValueError("missing boot entry")
        with open("generated/iap_pages.inc", "w") as f:
            for address in sorted(pages, reverse=True):
                words = struct.unpack("<1024I", pages[address])
                f.write("{%#x,{" % address + ",".join(map(hex, words)) + "}},\n")
    if app:
        if image != Path("probex.bin").read_bytes():
            raise ValueError("ELF/BIN mismatch")
        Path("probex.json").write_text(
            json.dumps(manifest(image, limit, version), indent=2) + "\n"
        )


if __name__ == "__main__":
    check(sys.argv[1], int(sys.argv[2]), sys.argv[3], *sys.argv[4:])
