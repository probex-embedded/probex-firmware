#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Exercise the JTAG chain CLI over a fake USB device, without PyUSB or hardware."""
import argparse
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import riscv_jtag_chain as cli

ID = 0x10307A6D
GEN = 0x12345678
HELLO = (0, 1, struct.pack("<BBBH", 2, 2, 0, 8180))
CONFIG = (0, 0x21, struct.pack("<II", 1, 1_000_000))
SCAN = (1, 0x41, b"")
RELEASE = (0, 0x23, b"")


def chain(rows, layout=1, total=10, capture=0x21, generation=GEN):
    dtms = sum(row[2] == 1 for row in rows)
    header = struct.pack("<BBBBIQ", len(rows), total, layout, dtms, generation, capture)
    return header + b"".join(struct.pack("<IBB", *row) for row in rows)


class Device:
    serial_number = "TEST-01"
    status = 0
    bad_tag = False

    def __init__(self):
        self.calls = []
        self.scan = chain([(ID, 5, 1), (0x790007A3, 5, 0)])
        self.info = bytearray(41)
        struct.pack_into("<BBBI4xII", self.info, 0, 1, 32, 1, GEN, ID, 0x71)

    def write(self, ep, raw, timeout):
        tunnel, flags, tag, size, opcode, aux = struct.unpack_from("<BBHHBB", raw)
        assert (ep, flags, tag, size, aux) == (2, 0, len(self.calls) + 1, len(raw) - 8, 0)
        self.calls.append((tunnel, opcode, raw[8:]))
        return len(raw)

    def read(self, ep, size, timeout):
        assert ep == 0x81 and size >= 128
        tunnel, opcode, body = self.calls[-1]
        status, tag = 0, len(self.calls)
        if (tunnel, opcode) == (0, 1):
            data = struct.pack("<BBBHII", 2, 0, 0, 8180, 1, 1_000_000)
        elif (tunnel, opcode) == (0, 0x21):
            data = struct.pack("<III", 1, GEN, struct.unpack_from("<I", body, 4)[0])
        elif (tunnel, opcode) == (1, 0x41):
            status = self.status
            data = b"" if status else self.scan
            tag += int(self.bad_tag)
        elif (tunnel, opcode) == (1, 1):
            data = self.info
        else:
            assert self.calls[-1] == RELEASE
            data = b""
        return struct.pack("<BBHHBB", tunnel, 5 if status else 1, tag, len(data), opcode, status) + data


class ChainTest(unittest.TestCase):
    def setUp(self):
        self.dev = Device()
        self.output = StringIO()

    def inspect(self, **options):
        with redirect_stdout(self.output):
            cli.run(self.dev, **options)
        return self.output.getvalue()

    def test_automatic(self):
        text = self.inspect(tap=0)
        self.assertIn("0x10307A6D", text)
        self.assertIn("0x790007A3", text)
        self.assertIn("this session only", text)
        self.assertEqual(self.dev.calls, [HELLO, CONFIG, SCAN, (1, 1, bytes([0, 2, 5, 5])), RELEASE])

    def test_ambiguous_does_not_guess(self):
        self.dev.scan = chain([(ID, 0, 2), (0, 0, 0)], 0, 13, 0x25)
        text = self.inspect()
        for part in ("BYPASS", "unverified", "--ir", "[0, 2, 5]", "13 bits", "5,8"):
            self.assertIn(part, text)
        self.assertNotIn("2,11", text)  # Only the first TAP exposes an ID.
        self.assertEqual(self.dev.calls, [HELLO, CONFIG, SCAN, RELEASE])

    def test_many_boundaries_only_print_a_sample(self):
        self.dev.scan = chain([(ID, 0, 2)] * 16, 0, 64, 0x5555555555555555)
        line = next(s for s in self.inspect().splitlines() if s.startswith("Possible layouts"))
        layouts = line.split(": ")[1].split()
        self.assertEqual(len(layouts), 8)
        for layout in layouts:
            widths = cli.parse_ir(layout)
            self.assertEqual((len(widths), sum(widths)), (16, 64))
        self.assertEqual(self.dev.calls, [HELLO, CONFIG, SCAN, RELEASE])

    def test_provided_layout_and_multiple_dtms(self):
        self.dev.scan = chain([(0x12345679, 5, 1), (ID, 8, 1)], 2, 13)
        self.inspect(hz=500_000, ir=cli.parse_ir("5,8"), tap=1)
        self.assertEqual(self.dev.calls, [HELLO, (0, 0x21, struct.pack("<II", 1, 500_000)),
                                          (1, 0x41, bytes([2, 5, 8])), (1, 1, bytes([1, 2, 5, 8])), RELEASE])

    def test_layout_only_does_not_select(self):
        self.dev.scan = chain([(ID, 5, 1), (ID, 8, 1)], 2, 13)
        text = self.inspect(ir=cli.parse_ir("5,8"))
        self.assertEqual(text.count("0x10307A6D"), 2)
        self.assertEqual(self.dev.calls, [HELLO, CONFIG, (1, 0x41, bytes([2, 5, 8])), RELEASE])

    def test_unverified_tap_never_selected(self):
        for index in (1, 2, -1):
            with self.assertRaisesRegex(RuntimeError, "verified DTM"):
                self.inspect(tap=index)
            self.assertEqual(self.dev.calls, [HELLO, CONFIG, SCAN, RELEASE])
            self.dev = Device()

    def test_reject_bad_chain_reply(self):
        for data in (b"", self.dev.scan[:-1], chain([(ID, 5, 1)], total=5, generation=GEN + 1),
                     chain([(ID, 5, 1)]), chain([(0, 5, 1)], total=5), chain([(ID, 5, 3)], total=5)):
            self.dev = Device()
            self.dev.scan = data
            with self.assertRaises(RuntimeError):
                self.inspect(tap=0)
            self.assertEqual(self.dev.calls, [HELLO, CONFIG, SCAN, RELEASE])

    def test_selection_must_confirm_transport_generation_and_id(self):
        for offset in (2, 3, 11):
            self.dev = Device()
            self.dev.info[offset] ^= 1
            with self.assertRaisesRegex(RuntimeError, "GET_INTERFACE_INFO"):
                self.inspect(tap=0)
            self.assertEqual(self.dev.calls[-1], RELEASE)

    def test_old_firmware(self):
        self.dev.status = 1
        with self.assertRaisesRegex(RuntimeError, "Update the firmware"):
            self.inspect()
        self.assertEqual(self.dev.calls, [HELLO, CONFIG, SCAN, RELEASE])

    def test_no_further_commands_after_wrong_tag(self):
        self.dev.bad_tag = True
        with self.assertRaisesRegex(RuntimeError, "tag"):
            self.inspect(tap=0)
        self.assertEqual(self.dev.calls, [HELLO, CONFIG, SCAN])

    def test_argument_and_device_selection(self):
        for text in ("", "5,", "1,5", "5,60", "five", "2," * 16 + "2"):
            with self.assertRaises(argparse.ArgumentTypeError):
                cli.parse_ir(text)
        other = Device()
        other.serial_number = "TEST-02"
        probes = [self.dev, other]
        for serial in (None, "missing"):
            with self.assertRaisesRegex(RuntimeError, "--serial"):
                cli.select_probe(probes, serial)
        self.assertIs(cli.select_probe(probes, "TEST-02"), other)
        self.assertIs(cli.select_probe([self.dev], None), self.dev)


if __name__ == "__main__":
    unittest.main()
