#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""CH32V317 only. Select a physical USB route, never the upstream LinkE."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import time

BASE = 0x08002000
META = 0x08037000
APP, IAP = 0x8003, 0x8317
START, END = bytes.fromhex("81020000"), bytes.fromhex("83020000")
HEADER = struct.Struct("<BBHHBB")


def manifest(data, limit, version):
    if not BASE < limit <= META or limit % 4096 or not 68 <= len(data) <= limit - BASE:
        raise ValueError("invalid layout or image size")
    if data[0] != 0x6F or data[64:68] != struct.pack("<I", BASE):
        raise ValueError("expected bare D8C application")
    if not re.fullmatch(r"\d+\.\d+\.\d+(?:\.\d+)?", version) or not data.startswith(
        f"PX:ch32v317:19:{limit}:{version}\0".encode(), 0x1E0
    ):
        raise ValueError("wrong firmware version")
    return dict(
        board="ch32v317",
        profile=19,
        base=BASE,
        limit=limit,
        meta=META,
        version=version,
        length=len(data),
        sha256=hashlib.sha256(data).hexdigest(),
    )


def load(path):
    data = path.read_bytes()
    info = json.loads(path.with_suffix(".json").read_text())
    if info != manifest(data, info["limit"], info["version"]):
        raise ValueError("manifest mismatch")
    return data, info


def frames(data):
    yield START
    for op in (0x80, 0x82):
        for i in range(0, len(data), 60):
            block = data[i : i + 60]
            yield struct.pack("<BBH", op, len(block), i & 65535) + block


def send(dev, data):
    if dev.write(2, data, timeout=3000) != len(data):
        raise IOError("short OUT")


def upgrade(dev, data):
    for i, p in enumerate(frames(data)):
        send(dev, p)
        if bytes(dev.read(0x82, 64, timeout=3000)) != b"\0\0":
            raise IOError(f"rejected frame {i}")
    send(dev, END)


def route(d):
    return ".".join(map(str, (d.bus, *d.port_numbers)))


def wait(path, expected=None, previous=None):
    import usb.core

    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        found = [
            d
            for d in usb.core.find(find_all=True, idVendor=0x34B7)
            if d.idProduct in (APP, IAP) and route(d) == path
        ]
        if len(found) > 1:
            raise IOError("ambiguous USB route")
        if found:
            d = found[0]
            if d.idProduct == previous:
                time.sleep(0.1)
                continue
            if expected and d.idProduct != expected:
                raise IOError("unexpected device")
            try:
                if d.product != (
                    "ProbeX CH32V317 IAP" if d.idProduct == IAP else "ProbeX CH32V317"
                ):
                    raise IOError("wrong product")
                if not d.serial_number.startswith("PX317-"):
                    raise IOError("wrong serial")
                return d
            except (usb.core.USBError, ValueError):
                pass
        time.sleep(0.1)
    raise TimeoutError(f"USB route {path}")


def request(dev, op, body=b"", tunnel=0, status=0):
    send(dev, HEADER.pack(tunnel, 0, 1, len(body), op, 0) + body)
    reply = bytes(dev.read(0x81, 4096, timeout=3000))
    if HEADER.unpack_from(reply) != (
        tunnel,
        5 if status else 1,
        1,
        len(reply) - 8,
        op,
        status,
    ):
        raise IOError(reply.hex())
    return reply[8:]


def identify(d):
    hello = request(d, 1, struct.pack("<BBBH", 2, 2, 0, 4096))
    info = request(d, 11)
    if len(hello) != 13 or hello[0] != 2 or info[:2] != bytes([1, 19]):
        raise IOError("wrong profile")
    version = info[5 : 5 + info[2]].decode()
    print(route(d), d.product, d.serial_number, version, flush=True)
    return version


def main():
    import usb.util

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--path", required=True, help="bus.port[.port...]")
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--image", type=Path)
    group.add_argument(
        "--exit", action="store_true", help="return from an untouched IAP request"
    )
    args = parser.parse_args()
    if args.image:
        data, info = load(args.image)
    dev = wait(args.path)
    if dev.idProduct == APP:
        identify(dev)
        if args.exit:
            raise ValueError("already running")
        request(dev, 10, b"\x03")
        usb.util.dispose_resources(dev)
        dev = wait(args.path, IAP, APP)
    if args.exit:
        if bytes(dev.ctrl_transfer(0xC0, 0x31, 0, 0, 1, timeout=3000)) != b"\x01":
            raise ValueError("no untouched, verified application")
        send(dev, END)
    else:
        if dev.serial_number != "PX317-IAP-" + str(info["limit"]):
            raise ValueError("IAP layout mismatch")
        upgrade(dev, data)
    usb.util.dispose_resources(dev)
    version = identify(wait(args.path, APP, IAP))
    if args.image and version != info["version"]:
        raise IOError("version mismatch")


if __name__ == "__main__":
    main()
