#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Inspect the four-wire JTAG chain on an idle USB ProbeX. HELLO starts a new session."""
import argparse
from itertools import combinations, islice
import struct
import sys

FRAME = struct.Struct("<BBHHBB")
CHAIN = struct.Struct("<BBBBIQ")
TAP = struct.Struct("<IBB")
LAYOUTS = ("ambiguous", "automatic", "provided")
STATES = ("excluded", "verified DTM", "unverified")
STATUS = ("OK", "UNSUPPORTED_OPCODE", "INVALID_ARGUMENT", "INVALID_STATE", "BUSY",
          "TIMEOUT", "CANCELLED", "RESOURCE_CONFLICT", "IO_FAULT", "LENGTH_MISMATCH",
          "NOT_CONFIGURED", "SAFETY_INTERLOCK", "OVERFLOW", "UNAVAILABLE", "VERSION_MISMATCH")


def parse_ir(text):
    try:
        lengths = bytes(int(item) for item in text.split(","))
    except ValueError as exc:
        raise argparse.ArgumentTypeError("expected comma-separated IR lengths, e.g. 5,8") from exc
    if len(lengths) > 16 or min(lengths) < 2 or sum(lengths) > 64:
        raise argparse.ArgumentTypeError("use 1–16 TAPs, at least 2 bits each and at most 64 bits total")
    return lengths


def select_probe(devices, serial):
    matches = [d for d in devices if serial is None or d.serial_number == serial]
    if len(matches) != 1:
        visible = ", ".join(d.serial_number or "(no serial)" for d in devices) or "none"
        raise RuntimeError(f"Expected one ProbeX. Use --serial to select a device. Visible probes: {visible}")
    return matches[0]


def show_candidates(rows, total, capture):
    starts = [i for i in range(total - 1) if (capture >> i) & 3 == 1]
    print(f"Possible Capture-IR 01 starts (bit offsets): {starts}")
    # A 64-bit capture can have 32 apparent boundaries. Bound both work and output.
    layouts = []
    if starts and starts[0] == 0:
        for middle in islice(combinations(starts[1:], len(rows) - 1), 4096):
            edges = (0, *middle, total)
            widths = [b - a for a, b in zip(edges, edges[1:])]
            if min(widths) >= 2 and any(row[0] and n >= 5 for row, n in zip(rows, widths)):
                layouts.append(",".join(map(str, widths)))
                if len(layouts) == 8:
                    break
    if layouts:
        print("Possible layouts (unverified sample): " + "  ".join(layouts))
    print(f"Use --ir with {len(rows)} documented IR lengths in TDO-to-TDI order, totaling {total} bits.")


class Probe:
    def __init__(self, device):
        self.device = device
        self.tag = 0
        self.synced = True

    def request(self, tunnel, opcode, body=b""):
        self.tag += 1
        frame = FRAME.pack(tunnel, 0, self.tag, len(body), opcode, 0) + body
        self.synced = False
        if self.device.write(0x02, frame, timeout=2000) != len(frame):
            raise RuntimeError("Short USB write")
        raw = bytes(self.device.read(0x81, 8192, timeout=2000))
        if len(raw) < FRAME.size:
            raise RuntimeError("Truncated ProbeX response")
        status = raw[7]
        if FRAME.unpack_from(raw) != (tunnel, 5 if status else 1, self.tag, len(raw) - FRAME.size, opcode, status):
            raise RuntimeError(f"Unexpected ProbeX response for tag {self.tag}")
        self.synced = True
        if status:
            if (tunnel, opcode, status) == (1, 0x41, 1):
                raise RuntimeError("Probe firmware lacks GET_JTAG_CHAIN (0x41). Update the firmware.")
            name = STATUS[status] if status < len(STATUS) else "unknown status"
            raise RuntimeError(f"Tunnel {tunnel:#04x} opcode {opcode:#04x} returned {name} ({status:#04x})")
        return raw[FRAME.size:]


def inspect(probe, generation, ir, tap):
    data = probe.request(1, 0x41, bytes([len(ir)]) + ir if ir else b"")
    if len(data) < CHAIN.size:
        raise RuntimeError("Truncated GET_JTAG_CHAIN header")
    count, total, layout, dtms, current, capture = CHAIN.unpack_from(data)
    if current != generation:
        raise RuntimeError("Transport generation changed during enumeration")
    if not (1 <= count <= 16 and 2 * count <= total <= 64 and layout < len(LAYOUTS)
            and len(data) >= CHAIN.size + count * TAP.size):
        raise RuntimeError("Invalid GET_JTAG_CHAIN response")
    rows = [TAP.unpack_from(data, CHAIN.size + i * TAP.size) for i in range(count)]
    lengths = bytes(length for _, length, _ in rows)
    if (layout == 2) != bool(ir) or (ir and ir != lengths):
        raise RuntimeError("Firmware returned a different IR layout")
    if (layout and (min(lengths) < 2 or sum(lengths) != total)) or (not layout and any(lengths)):
        raise RuntimeError("Inconsistent IR lengths")
    if (dtms != sum(state == 1 for _, _, state in rows)
            or any(state >= len(STATES) or ident == 0xffffffff or (ident and not ident & 1)
                   or (state == 1 and (not ident or length < 5)) for ident, length, state in rows)):
        raise RuntimeError("Invalid TAP records")

    print(f"TDO -> TDI   {count} TAPs   IR {total} bits ({LAYOUTS[layout]})   {dtms} verified DTMs")
    print("TAP  IDCODE      IR  Status")
    for index, (ident, length, state) in enumerate(rows):
        label = f"0x{ident:08X}" if ident else "BYPASS"
        print(f"{index:>3}  {label:10}  {length or '?':>2}  {STATES[state]}")
    if not layout:
        show_candidates(rows, total, capture)
    if tap is None:
        return
    if not 0 <= tap < count or rows[tap][2] != 1:
        raise RuntimeError(f"TAP {tap} is not a verified DTM")
    info = probe.request(1, 1, bytes([tap, count]) + lengths)
    if (len(info) < 41 or info[2] != 1 or struct.unpack_from("<I4xI", info, 3) != (generation, rows[tap][0])):
        raise RuntimeError("GET_INTERFACE_INFO did not confirm the selected JTAG generation and IDCODE")
    print(f"Verified TAP {tap} for this session only. A new session must select it again.")


def run(device, hz=1_000_000, ir=None, tap=None):
    probe = Probe(device)
    hello = probe.request(0, 1, struct.pack("<BBBH", 2, 2, 0, 8180))
    if len(hello) < 13 or hello[0] != 2:
        raise RuntimeError("Invalid ProbeX V2 HELLO")
    config = probe.request(0, 0x21, struct.pack("<II", 1, hz))
    try:
        if len(config) < 12 or config[0] != 1:
            raise RuntimeError("Expected a four-wire JTAG configuration")
        generation, actual = struct.unpack_from("<II", config, 4)
        print(f"ProbeX {device.serial_number}   JTAG {actual} Hz   generation {generation}")
        inspect(probe, generation, ir, tap)
    finally:
        # Never send another command after a timeout or a mismatched frame.
        if probe.synced:
            pending = sys.exc_info()[0]
            try:
                probe.request(0, 0x23)
            except (OSError, RuntimeError) as exc:
                if pending is None:
                    raise
                print(f"Warning: JTAG release failed ({exc})", file=sys.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", help="exact USB serial number (required with multiple probes)")
    parser.add_argument("--hz", type=int, default=1_000_000, help="JTAG clock in Hz (default 1000000)")
    parser.add_argument("--ir", type=parse_ir, help="try known IR lengths in TDO-to-TDI order, e.g. 5,8")
    parser.add_argument("--tap", type=int, help="select and verify a DTM in this session (TDO index 0)")
    args = parser.parse_args()
    if not 1 <= args.hz <= 0xffffffff or (args.tap is not None and not 0 <= args.tap < 16):
        parser.error("expected a positive 32-bit clock and TAP index 0–15")
    try:
        import usb.core
        import usb.util
    except ImportError:
        parser.exit(1, "Install PyUSB and libusb to access a ProbeX over USB.\n")
    try:
        devices = list(usb.core.find(find_all=True, idVendor=0x34B7, idProduct=0x8003))
        try:
            device = select_probe(devices, args.serial)
            usb.util.claim_interface(device, 0)
            run(device, args.hz, args.ir, args.tap)
        finally:
            for device in devices:
                usb.util.dispose_resources(device)
    except (OSError, RuntimeError, ValueError) as exc:
        parser.exit(1, f"ProbeX: {exc}\n")


if __name__ == "__main__":
    main()
