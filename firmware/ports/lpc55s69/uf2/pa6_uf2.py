#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Build, inspect or deliver a ProbeX MCU-Link Base PA6 update."""
import argparse
from pathlib import Path
import re
import struct
import time
import zlib

APP, CAPACITY = 0x10000, 0x7fe00
BOARD, MAGIC = 0x36415058, 0x33465850
VID, NORMAL, LOADER = 0x34b7, 0x8003, 0x80a6
PRODUCT = {NORMAL: "ProbeX MCU-Link PA6", LOADER: "ProbeX MCU-Link PA6 UF2"}


def check_vectors(image, start, maximum):
    if not 1024 <= len(image) <= maximum:
        raise ValueError("Image size outside slot")
    sp, reset = struct.unpack_from("<II", image)
    if (sp != 0x20031800 or not reset & 1 or
            not start + 512 <= reset < start + len(image)):
        raise ValueError(f"Wrong vector table for 0x{start:x}")
    if struct.unpack_from("<4I", image, 0x1f0) != (BOARD, MAGIC, start, APP + CAPACITY):
        raise ValueError(f"Wrong PA6 direct-write layout or role for 0x{start:x}")


def encode(app):
    app = app.ljust((len(app) + 511) & ~511, b"\xff")
    check_vectors(app, APP, CAPACITY)
    crc = zlib.crc32(app)
    manifest = struct.pack("<4I", MAGIC, BOARD, len(app), crc)
    tags = struct.pack("<7I", 0xc8a72908, BOARD, 0x6192df10, len(app), crc, MAGIC, 0)
    blocks = bytearray()
    for pos in range(0, len(app), 256):
        header = struct.pack("<8I", 0x0a324655, 0x9e5d5157, 0xa000, APP + pos,
                             256, pos // 256, len(app) // 256, 0x2abc77ec)
        blocks += (header + app[pos:pos+256] + tags).ljust(508, b"\0") + struct.pack("<I", 0x0ab16f30)
    return bytes(blocks), manifest


def validate(blob):
    if len(blob) % 1024 or not 2048 <= len(blob) <= CAPACITY * 2:
        raise ValueError("Truncated or oversized UF2")
    image = b"".join(blob[i+32:i+288] for i in range(0, len(blob), 512))
    canonical, manifest = encode(image)
    if blob != canonical:
        raise ValueError("Invalid PA6 UF2 header, block order, board tag or CRC")
    return manifest


def pack(boot, app):
    check_vectors(boot, 0, APP)
    uf2, manifest = encode(app)
    if validate(uf2) != manifest:
        raise ValueError("UF2 round trip failed")
    factory = (boot.ljust(APP, b"\xff") + app.ljust(CAPACITY, b"\xff") +
               manifest.ljust(512, b"\0"))
    Path("pa6-factory.bin").write_bytes(factory)
    Path("pa6-app.uf2").write_bytes(uf2)


def find(serial, ports=None, pid=None, seconds=3):
    import usb.core
    end = time.monotonic() + seconds
    while True:
        matches = []
        for d in usb.core.find(find_all=True, idVendor=VID):
            if d.idProduct not in PRODUCT or (pid and d.idProduct != pid):
                continue
            if ports and (d.bus, d.port_numbers) != ports:
                continue
            try:
                if d.serial_number == serial and d.product == PRODUCT[d.idProduct]:
                    d.get_active_configuration()
                    matches.append(d)
            except usb.core.USBError:
                continue
        if len(matches) > 1:
            raise RuntimeError("Ambiguous serial number")
        if matches:
            return matches[0]
        if time.monotonic() >= end:
            raise RuntimeError(f"{serial} did not enumerate in expected mode. Check USB permissions and J3.")
        time.sleep(0.15)


def query(dev, seq, op, body=b""):
    frame = struct.pack("<BBHHBB", 0, 0, seq, len(body), op, 0) + body
    if dev.write(2, frame, timeout=2000) != len(frame):
        raise RuntimeError("Short ProbeX write")
    reply = bytes(dev.read(0x81, 8192, timeout=2500))
    if len(reply) < 8 or reply[:8] != struct.pack("<BBHHBB", 0, 1, seq, len(reply)-8, op, 0):
        if op == 10 and reply[7:8] == b"\x0d":
            raise RuntimeError("Standalone firmware. Install pa6-factory.bin once via J3 ISP.")
        raise RuntimeError(f"Unexpected ProbeX response to {op:#x}: {reply[:8].hex()}")
    return reply[8:]


def application(dev, enter=False, expected=None):
    import usb.core
    import usb.util
    usb.util.claim_interface(dev, 0)
    try:
        if query(dev, 1, 1, struct.pack("<BBBH", 2, 2, 0, 8180))[:2] != b"\2\0":
            raise RuntimeError("Unexpected protocol version")
        info = query(dev, 2, 11)
        if len(info) < 5 or info[:2] != bytes([1, 18]) or len(info) < 5 + sum(info[2:5]):
            raise RuntimeError("Not PA6 profile 18")
        offset = 5
        fields = []
        for length in info[2:5]:
            fields.append(info[offset:offset+length].decode("ascii", "replace"))
            offset += length
        print(dev.serial_number, *fields)
        if enter:
            try:
                record = bytes(dev.ctrl_transfer(0xc0, 0x53, 0x5041, 6, 16, timeout=2000))
            except usb.core.USBError as exc:
                raise RuntimeError("Cannot confirm PA6 layout. Check USB or install factory via J3 ISP.") from exc
            if record[:8] != struct.pack("<II", MAGIC, BOARD) or len(record) != 16:
                raise RuntimeError("Legacy or missing PA6 manifest. Install factory via J3 ISP.")
            query(dev, 3, 10, b"\2")
        elif expected is not None:
            actual = bytes(dev.ctrl_transfer(0xc0, 0x53, 0x5041, 6, 16, timeout=2000))
            if actual != expected:
                raise RuntimeError("Booted image manifest differs from submitted UF2")
    finally:
        usb.util.dispose_resources(dev)


def update(serial, blob):
    import usb.util
    manifest = validate(blob) if blob is not None else None
    dev = find(serial)
    ports = dev.bus, dev.port_numbers
    if dev.idProduct == NORMAL:
        application(dev, enter=True)
        dev = find(serial, ports, LOADER, 15)
    try:
        if dev.bcdDevice != 0x0200:
            raise RuntimeError("PA6 direct-write UF2 needs loader 2.0. Install the new factory image via ROM ISP.")
        print(serial, "UF2 ready")
        if blob is None:
            return
        # Control endpoint only. No mounts, raw disks or driver detachment.
        if dev.ctrl_transfer(0x40, 0x51, 0x5041, 6, b"", timeout=3000) != 0:
            raise RuntimeError("UF2 begin failed")
        for pos in range(0, len(blob), 512):
            if dev.ctrl_transfer(0x40, 0x52, 0x5041, 6, blob[pos:pos+512], timeout=3000) != 512:
                raise RuntimeError(f"Short write at block {pos // 512}")
    finally:
        usb.util.dispose_resources(dev)
    application(find(serial, ports, NORMAL, 45), expected=manifest)
    print(serial, "OK, installed CRC32 %08x" % struct.unpack_from("<I", manifest, 12)[0])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="cmd", required=True)
    build = commands.add_parser("pack")
    build.add_argument("loader", type=Path)
    build.add_argument("app", type=Path)
    for name in ("check", "enter", "update", "verify"):
        cmd = commands.add_parser(name)
        if name != "check":
            cmd.add_argument("--serial", required=True)
        if name != "enter":
            cmd.add_argument("uf2", type=Path)
    args = parser.parse_args()
    if args.cmd == "pack":
        pack(args.loader.read_bytes(), args.app.read_bytes())
    elif args.cmd == "check":
        m = validate(args.uf2.read_bytes())
        print("PA6 %d bytes, CRC32 %08x" % struct.unpack_from("<II", m, 8))
    elif not re.fullmatch(r"PXML-[0-9A-F]{8}", args.serial):
        parser.error("Use the complete PXML-XXXXXXXX serial number")
    elif args.cmd == "verify":
        manifest = validate(args.uf2.read_bytes())
        application(find(args.serial, pid=NORMAL), expected=manifest)
        print(args.serial, "OK, installed CRC32 %08x" % struct.unpack_from("<I", manifest, 12)[0])
    else:
        update(args.serial, args.uf2.read_bytes() if args.cmd == "update" else None)


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, ValueError, OSError, ImportError) as error:
        raise SystemExit(str(error))
