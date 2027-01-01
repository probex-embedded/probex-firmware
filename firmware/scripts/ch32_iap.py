#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""CH32V30x (CH32V317 / WCH-LinkE) IAP flasher. Always select a physical USB route."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import time

BASE = 0x08002000
META = 0x08037000
WCHLINKE_APP_END = 0x08020000
WCHLINKE_META = 0x08037F00
APP_VID, APP = 0x34B7, 0x8003
IAP = 0x8317
WCH_VID, WCH_RV_PID = 0x1A86, 0x8010
FACTORY_IAP_VID, FACTORY_IAP_PID = 0x4348, 0x55E0
START, END = bytes.fromhex("81020000"), bytes.fromhex("83020000")
FACTORY_ENTER_IAP = bytes.fromhex("810f0101")
HEADER = struct.Struct("<BBHHBB")

BOARDS = {
    "ch32v317": dict(
        profile=19,
        app_end=META,
        meta=META,
        sram_limit_kib=84,
        vec_off=64,
        size_header=True,
        magic=None,
        product="ProbeX CH32V317",
        serial_prefix="PX317-",
        iap_vid=APP_VID,
        iap_pid=IAP,
        iap_product="ProbeX CH32V317 IAP",
        iap_serial_prefix="PX317-IAP-",
        factory_iap=False,
    ),
    "wchlinke": dict(
        profile=20,
        app_end=WCHLINKE_APP_END,
        meta=WCHLINKE_META,
        sram_limit_kib=26,
        vec_off=56,
        size_header=False,
        magic=(0x50, struct.pack("<2I", 0x12345678, 0x39373533)),
        product="ProbeX WCH-LinkE",
        serial_prefix="PXWLE-",
        iap_vid=FACTORY_IAP_VID,
        iap_pid=FACTORY_IAP_PID,
        iap_product=None,
        iap_serial_prefix=None,
        factory_iap=True,
    ),
}


def manifest(data, limit, version, board="ch32v317"):
    if board not in BOARDS:
        raise ValueError(f"unsupported board {board!r}")
    cfg = BOARDS[board]
    if limit != cfg["meta"] or not 68 <= len(data) <= cfg["app_end"] - BASE:
        raise ValueError("invalid layout or image size")
    vec_off = cfg["vec_off"]
    if (struct.unpack_from("<I", data, 0)[0] & 0xFFF) != 0x06F or data[
        vec_off : vec_off + 4
    ] != struct.pack("<I", BASE):
        raise ValueError("expected bare D8C application")
    if cfg["size_header"]:
        expected_len, expected_inv = struct.unpack_from("<2I", data, 4)
        if expected_len != len(data) or expected_inv != (~expected_len & 0xFFFFFFFF):
            raise ValueError("embedded image size mismatch")
    if cfg["magic"] is not None:
        magic_off, magic_bytes = cfg["magic"]
        if data[magic_off : magic_off + len(magic_bytes)] != magic_bytes:
            raise ValueError("missing factory IAP bootloader magic")
    if not re.fullmatch(r"\d+\.\d+\.\d+(?:\.\d+)?", version) or not data.startswith(
        f"PX:{board}:{cfg['profile']}:{limit}:{version}\0".encode(), 0x1E0
    ):
        raise ValueError("wrong firmware version")
    return dict(
        board=board,
        profile=cfg["profile"],
        base=BASE,
        limit=limit,
        meta=cfg["meta"],
        version=version,
        length=len(data),
        sha256=hashlib.sha256(data).hexdigest(),
    )


def load(path):
    data = path.read_bytes()
    info = json.loads(path.with_suffix(".json").read_text())
    board = info.get("board", "ch32v317")
    if info != manifest(data, info["limit"], info["version"], board=board):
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


def wait(path, expected=None, previous=None, board="ch32v317"):
    import usb.core

    cfg = BOARDS[board]
    allowed = [(APP_VID, APP), (cfg["iap_vid"], cfg["iap_pid"])]
    if cfg["factory_iap"]:
        allowed.append((WCH_VID, WCH_RV_PID))
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        found = []
        for vid, pid in allowed:
            for d in usb.core.find(find_all=True, idVendor=vid, idProduct=pid):
                if route(d) == path:
                    found.append(d)
        if len(found) > 1:
            raise IOError("ambiguous USB route")
        if found:
            d = found[0]
            pair = (d.idVendor, d.idProduct)
            prev_pair = (
                previous
                if isinstance(previous, tuple)
                else (APP_VID, previous) if previous is not None else None
            )
            exp_pair = (
                expected
                if isinstance(expected, tuple)
                else (APP_VID, expected) if expected is not None else None
            )
            if prev_pair and pair == prev_pair:
                time.sleep(0.1)
                continue
            if exp_pair and pair != exp_pair:
                raise IOError("unexpected device")
            try:
                if pair == (APP_VID, APP):
                    if d.product != cfg["product"]:
                        raise IOError("wrong product")
                    if not d.serial_number.startswith(cfg["serial_prefix"]):
                        raise IOError("wrong serial")
                elif pair == (cfg["iap_vid"], cfg["iap_pid"]) and not cfg["factory_iap"]:
                    if d.product != cfg["iap_product"]:
                        raise IOError("wrong product")
                    if not d.serial_number.startswith(cfg["serial_prefix"]):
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


def identify(d, board="ch32v317"):
    cfg = BOARDS[board]
    hello = request(d, 1, struct.pack("<BBBH", 2, 2, 0, 4096))
    info = request(d, 11)
    if len(hello) != 13 or hello[0] != 2 or info[:2] != bytes([1, cfg["profile"]]):
        raise IOError("wrong profile")
    version = info[5 : 5 + info[2]].decode()
    print(route(d), d.product, d.serial_number, version, flush=True)
    return version


def main():
    import usb.util

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--path", required=True, help="bus.port[.port...]")
    parser.add_argument(
        "--board",
        choices=tuple(BOARDS),
        default=None,
        help="target board (inferred from --image manifest when omitted; defaults to ch32v317)",
    )
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--image", type=Path)
    group.add_argument(
        "--exit", action="store_true", help="return from an untouched IAP request"
    )
    args = parser.parse_args()
    if args.image:
        data, info = load(args.image)
        if args.board and args.board != info["board"]:
            raise ValueError(f"board mismatch: {args.board} != {info['board']}")
        board = info["board"]
    else:
        board = args.board or "ch32v317"
    cfg = BOARDS[board]
    iap_pair = (cfg["iap_vid"], cfg["iap_pid"])
    app_pair = (APP_VID, APP)
    dev = wait(args.path, board=board)
    pair = (dev.idVendor, dev.idProduct)
    if pair == app_pair:
        identify(dev, board=board)
        if args.exit:
            raise ValueError("already running")
        request(dev, 10, b"\x03")
        usb.util.dispose_resources(dev)
        dev = wait(args.path, iap_pair, app_pair, board=board)
    elif pair == (WCH_VID, WCH_RV_PID):
        if args.exit:
            raise ValueError("already running factory WCH-LinkE firmware")
        dev.write(0x01, FACTORY_ENTER_IAP, timeout=1000)
        usb.util.dispose_resources(dev)
        dev = wait(args.path, iap_pair, pair, board=board)
    if args.exit:
        if not cfg["factory_iap"]:
            if bytes(dev.ctrl_transfer(0xC0, 0x31, 0, 0, 1, timeout=3000)) != b"\x01":
                raise ValueError("no untouched, verified application")
        send(dev, END)
    else:
        if not cfg["factory_iap"] and dev.serial_number != cfg["iap_serial_prefix"] + str(info["limit"]):
            raise ValueError("IAP layout mismatch")
        if cfg["factory_iap"]:
            try:
                dev.set_configuration()
            except Exception:
                pass
            usb.util.claim_interface(dev, 0)
        upgrade(dev, data)
    usb.util.dispose_resources(dev)
    version = identify(wait(args.path, app_pair, iap_pair, board=board), board=board)
    if args.image and version != info["version"]:
        raise IOError("version mismatch")


if __name__ == "__main__":
    main()
