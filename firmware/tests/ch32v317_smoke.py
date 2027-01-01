#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Hardware test. Only writes the scratch object of the matching L103 ELF."""

import argparse
import concurrent.futures
from pathlib import Path
import struct
import sys
import time
import serial
from serial.tools.list_ports import comports
from elftools.elf.elffile import ELFFile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from ch32_iap import APP, identify, request, wait


def test(dev, uart, elf):
    def rv(op, b=b""):
        return request(dev, op, b, tunnel=1)

    def read(a):
        return int.from_bytes(rv(3, struct.pack("<I", a)), "little")

    def memory(a, n=4, w=4, data=None):
        header = struct.pack("<BHQ", w, n // w, a)
        return rv(0x12, header) if data is None else rv(0x13, header + b"\0" + data)

    def sym(name):
        return elf.get_section_by_name(".symtab").get_symbol_by_name(name)[0]

    def echo(n):
        pattern = bytes(range(256)) * (n // 256 + 1)
        assert uart.write(pattern[:n]) == n
        result = uart.read(n)
        assert result == pattern[:n], (n, len(result))

    def stats():
        return struct.unpack("<11I", request(dev, 12))

    identify(dev)
    for dest in (b"", b"\1", b"\2", b"\xff"):
        request(dev, 10, dest, status=13)
    request(dev, 10, b"\3\0", status=9)
    for n in (64, 128, 129, 2048):
        request(dev, 11, bytes(n - 8), status=9)
    links = request(dev, 0x20)
    enabled = [k for k in range(1, links[0] + 1) if links[5 + (k - 1) * 24]]
    print("enabled", enabled)
    assert set(enabled) <= {5, 6} and 6 in enabled
    time.sleep(0.1)
    uart.reset_input_buffer()
    for n in (1, 59, 63, 64, 65, 256, 1024):
        echo(n)
    for hz in (100000, 500000):
        for attempt in range(2):
            request(dev, 0x21, struct.pack("<II", 6, hz))
            try:
                assert read(127) == 0x10310710
                print(hz, attempt, "CPBR", hex(read(124)), "DMSTATUS", hex(read(17)))
                rv(5)
                assert read(17) & 0x400
                before = stats()
                with concurrent.futures.ThreadPoolExecutor(1) as pool:
                    job = pool.submit(echo, 8192)
                    n = 0
                    while not job.done():
                        assert read(127) == 0x10310710 and read(17) & 0x400
                        n += 1
                    job.result()
                after = stats()
                print("pairs", n, "CDC deltas", [b - a for a, b in zip(before, after)])
                assert n > 0 and after[2] == before[2] and after[4:] == before[4:]
                counts = []
                for _ in range(2):
                    rv(8)
                    try:
                        assert memory(sym("signature")["st_value"]) == struct.pack(
                            "<I", 0x4C313033
                        )
                        assert memory(sym("version")["st_value"]) == struct.pack(
                            "<I", 1
                        )
                        counter = sym("counter")["st_value"]
                        counts.append(memory(counter))
                        scratch = sym("scratch")
                        assert (
                            scratch["st_size"] == 256
                            and 0x20000000 <= scratch["st_value"] <= 0x20004F00
                        )
                        # 8-byte header plus 56 bytes exercises the full-speed IN ZLP.
                        a = scratch["st_value"]
                        assert memory(a, 56) == memory(a, 28) + memory(a + 28, 28)
                        for width in (1, 4):
                            a = scratch["st_value"] + (width == 1)
                            saved = memory(a, 16, width)
                            try:
                                memory(a, 16, width, bytes(range(16)))
                                assert memory(a, 16, width) == bytes(range(16))
                            finally:
                                memory(a, 16, width, saved)
                                assert memory(a, 16, width) == saved
                        assert memory(counter) == counts[-1]
                    finally:
                        rv(9)
                    time.sleep(0.03)
                assert counts[0] != counts[1]
            finally:
                request(dev, 0x23)
    print("PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--path", required=True)
    parser.add_argument("elf", type=Path)
    args = parser.parse_args()
    if not __debug__:
        raise RuntimeError("requires assertions")
    dev = wait(args.path, APP)
    ports = [
        p.device
        for p in comports()
        if p.serial_number == dev.serial_number
        and p.vid == dev.idVendor
        and p.pid == APP
    ]
    if len(ports) != 1:
        raise IOError(ports)
    with args.elf.open("rb") as f, serial.Serial(
        ports[0], 115200, timeout=3, write_timeout=3
    ) as uart:
        test(dev, uart, ELFFile(f))
