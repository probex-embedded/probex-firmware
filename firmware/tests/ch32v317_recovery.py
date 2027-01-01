#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Destructive V317 bench test. Requires a matching application to restore."""

import argparse
from pathlib import Path
import sys
import time
import usb.util

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from ch32_iap import (
    APP,
    IAP,
    BASE,
    HEADER,
    START,
    END,
    load,
    send,
    wait,
    identify,
    upgrade,
    frames,
    request,
)


def test(path, image):
    data, info = load(image)
    app = wait(path, APP)
    old = identify(app)
    send(app, HEADER.pack(0, 0, 2, 1, 10, 0) + b"\3")
    time.sleep(0.5)
    assert wait(path, APP).address == app.address
    assert bytes(app.read(0x81, 512, timeout=2000)) == HEADER.pack(0, 1, 2, 0, 10, 0)
    usb.util.dispose_resources(app)

    def enter():
        dev = wait(path, IAP, APP)
        if dev.serial_number != "PX317-IAP-" + str(info["limit"]):
            raise ValueError("layout mismatch")
        assert bytes(dev.ctrl_transfer(0xC0, 0x31, 0, 0, 1)) == b"\1"
        return dev

    dev = enter()
    send(dev, END)
    usb.util.dispose_resources(dev)
    app = wait(path, APP, IAP)
    assert identify(app) == old
    request(app, 10, b"\3")
    usb.util.dispose_resources(app)
    dev = enter()

    def check(frame, ok):
        send(dev, frame)
        result = bytes(dev.read(0x82, 64, timeout=3000))
        assert len(result) == 2 and (result == b"\0\0") == ok, (frame[:4], result)

    check(START, True)
    assert bytes(dev.ctrl_transfer(0xC0, 0x31, 0, 0, 1)) == b"\0"
    check(END, False)
    for packet in (b"\x80\1", b"\x80\1\1\0x", b"\x82\1\0\0x"):
        check(START, True)
        check(packet, False)
    one = b"\x80\1\0\0x"
    for packet in (one, b"\x82\1\0\0y"):
        check(START, True)
        check(one, True)
        check(packet, False)
        check(END, False)
    # Short (1 B) and truncated (4096 B) verified transfers must fail END and stay in IAP.
    for partial in (b"x", data[:4096]):
        for packet in frames(partial):
            check(packet, True)
        check(END, False)
    # Fill the entire application with the supplied firmware and erased padding.
    capacity = info["limit"] - BASE
    for packet in frames(data.ljust(capacity, b"\xff")):
        if packet[0] == 0x82:
            break
        check(packet, True)
    check(b"\x80\1" + (capacity & 65535).to_bytes(2, "little") + b"x", False)
    check(END, False)
    print("limit and malformed packets rejected, restarting")
    upgrade(dev, data)
    usb.util.dispose_resources(dev)
    assert identify(wait(path, APP, IAP)) == info["version"]
    print("PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--path", required=True)
    parser.add_argument("--image", type=Path, required=True)
    args = parser.parse_args()
    if not __debug__:
        raise RuntimeError("requires assertions")
    test(args.path, args.image)
