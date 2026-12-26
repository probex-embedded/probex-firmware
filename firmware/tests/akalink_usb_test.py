# SPDX-License-Identifier: BSD-3-Clause
"""Inspect final USB tables and entry points in one unified akaLink ELF."""
from pathlib import Path
import struct
import subprocess
import sys


def check(directory, pro):
    root = Path(directory) / "output"
    elf = root / "probex.elf"
    binary = (root / "probex.bin").read_bytes()
    base = 0x80020000
    symbols = {}
    for line in subprocess.check_output([sys.argv[1], "-t", elf], text=True).splitlines():
        fields = line.replace(".hidden", "").split()
        if len(fields) >= 5:
            symbols[fields[-1]] = int(fields[0], 16), int(fields[-2], 16)
    assert symbols["_start"][0] == base + 4
    family = 0x0a4d5048
    assert struct.unpack_from("<I", binary)[0] == family
    assert struct.unpack_from("<I", (root / "probex.uf2").read_bytes(), 28)[0] == family
    assert (b"ProbeX Pro\0" if pro else b"ProbeX Lite\0") in binary
    assert b"ProbeX J103.17 Log RX" in binary
    for kind in ("config", "other_speed"):
        for speed in ("hs", "fs"):
            addr, size = symbols[f"s_{kind}_descriptor_{speed}" + ("_log" if pro else "")]
            buf = binary[addr-base:addr-base+size]
            count = 5 if pro else 3
            assert len(buf) == size == int.from_bytes(buf[2:4], "little")
            assert buf[4] == count and buf[1] == (2 if kind == "config" else 7)
            interfaces, endpoints, associations = [], {}, []
            while buf:
                length, dtype = buf[:2]
                assert 2 <= length <= len(buf)
                if dtype == 4:
                    assert buf[5] == (0xff, 2, 10, 2, 10)[buf[2]]  # vendor, CDC control/data
                    interfaces.append(buf[2])
                elif dtype == 11:
                    associations.append((buf[2], buf[3]))
                elif dtype == 5:
                    ep = buf[2]
                    assert ep not in endpoints
                    endpoints[ep] = interfaces[-1]
                    if buf[3] == 2:
                        high = (speed == "hs") == (kind == "config")
                        assert int.from_bytes(buf[4:6], "little") == (512 if high else 64)
                elif dtype == 0x24 and buf[2] == 6:
                    assert buf[3:5] == bytes([interfaces[-1], interfaces[-1]+1])
                buf = buf[length:]
            assert interfaces == list(range(count))
            assert associations == [(i, 2) for i in range(1, count, 2)]
            expected = {0x81: 0, 0x02: 0, 0x85: 1, 0x04: 2, 0x83: 2}
            if pro:
                expected.update({0x87: 3, 0x06: 4, 0x86: 4})
            assert endpoints == expected, endpoints
    print("Pro" if pro else "Lite", "entry, family and all four USB configurations verified")


check(sys.argv[2], True)
check(sys.argv[2], False)
