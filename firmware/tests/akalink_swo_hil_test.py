# SPDX-License-Identifier: BSD-3-Clause
"""Offline USB transcripts. No USB or serial module is imported."""
from contextlib import contextmanager, redirect_stdout, redirect_stderr
from io import StringIO
import signal
import struct
import sys
import unittest
from types import SimpleNamespace
from unittest.mock import Mock, patch

import akalink_swo_hil as hil


class Device:
    serial_number = "PXLITE-00000001"

    def __init__(self, profile=6):
        self.steps = []
        self.capture_id = 41
        self.add(0, 1, struct.pack("<BBBH", 2, 2, 0, 8180), b"\x02" + bytes(12))
        self.add(0, 11, b"", bytes([1, profile, 1, 0, 0]) + b"v")

    def add(self, tunnel, op, body, reply=b"", status=0, stop=False):
        self.steps.append((tunnel, op, body, reply, status, stop))

    def swo(self, op, state, offset=0, remaining=0, data=b"", flags=0, stop=False, maximum=8000000):
        if op == 1:
            self.capture_id += 1
        arg = 0 if op == 0 else 2000000 if op == 1 else self.capture_id
        header = struct.pack("<BBBBIIIII", 1, op, flags, state, self.capture_id,
                             maximum if op == 0 else 2000000, offset, remaining, 8192)
        self.add(3, 17, struct.pack("<BI", op, arg), header + data, stop=stop)

    def write(self, ep, packet, timeout):
        t, op, body, reply, status, stop = self.steps.pop(0)
        tag = struct.unpack_from("<H", packet, 2)[0]
        if ep != 2 or not tag or packet != struct.pack("<BBHHBB", t, 0, tag, len(body), op, 0) + body:
            raise AssertionError(f"unexpected request {packet.hex()}")
        self.raw = struct.pack("<BBHHBB", t, 5 if status else 1, tag, len(reply), op, status) + reply
        if stop is True:
            signal.raise_signal(signal.SIGINT)
        elif stop:
            stop()
        return len(packet)

    def read(self, ep, size, timeout):
        if ep != 0x81:
            raise AssertionError("wrong IN endpoint")
        return self.raw


class Port:
    def __init__(self):
        self.history = []
        self.fail_low = False

    @property
    def dtr(self):
        return self.history[-1]

    @dtr.setter
    def dtr(self, value):
        self.history.append(value)
        if not value and self.fail_low:
            raise OSError("DTR failed")

    def close(self):
        self.history.append("close")

    def reset_input_buffer(self):
        pass

    def read(self, n):
        return b"CDC!CDC!"


@contextmanager
def fake_serial():
    port = Port()
    desc = SimpleNamespace(vid=hil.VID, pid=hil.PID, serial_number=Device.serial_number, device="fake")
    tools = SimpleNamespace(list_ports=SimpleNamespace(comports=lambda: [desc]))
    uart = SimpleNamespace(Serial=Mock(return_value=port), tools=tools)
    with patch.dict(sys.modules, {"serial": uart, "serial.tools": tools}):
        yield port


class TestHil(unittest.TestCase):
    def setUp(self):
        self.args = SimpleNamespace(serial=Device.serial_number, baud=2000000, seconds=None,
                                    max_idle=None, min_bytes=1, require_tail=True, output=None, recover=False,
                                    marker=b"CDC!", cdc_baud=115200, bypass_ir=5)
        self.out = StringIO()
        self.redirect = redirect_stdout(self.out)
        self.redirect.__enter__()
        self.addCleanup(self.redirect.__exit__, None, None, None)
        self.err = StringIO()
        redirect = redirect_stderr(self.err)
        redirect.__enter__()
        self.addCleanup(redirect.__exit__, None, None, None)
        for sig in (signal.SIGINT, signal.SIGTERM):
            self.addCleanup(self.check_handler, sig, signal.getsignal(sig))

    def check_handler(self, sig, saved):
        self.assertEqual(signal.getsignal(sig), saved)

    def test_cli_uses_firmware_limits(self):
        argv = ["hil", "--serial", "PXLITE-00000001", "--baud", "10000000"]
        with patch.object(sys, "argv", argv), patch.object(hil, "open_probe"), patch.object(hil, "run") as run:
            hil.main()
            self.assertEqual(run.call_args.args[1].baud, 10000000)

    def test_rates_sets(self):
        for continuous, rates, accepted, rejected in [
            (8000000, (), 10000, 9999),
            (8000000, (10000000,), 10000000, 8000001),
            (8000000, (10000000,), 8000000, 9999999),
            (1000000, (2000000, 8000000), 2000000, 1000001),
            (0, (10000, 8000000), 8000000, 2000000),
        ]:
            for baud in (accepted, rejected):
                dev = Device()
                maximum = rates[-1] if rates else continuous
                dev.swo(hil.CAPS, 0, flags=0x80, maximum=maximum)
                raw = struct.pack("<BBBBIII", 1, 6, 1, len(rates), 10000, maximum, continuous)
                dev.add(3, 17, struct.pack("<BI", 6, 0), raw + struct.pack(f"<{len(rates)}I", *rates))
                probe = hil.Probe(dev)
                probe.identify()
                caps = probe.swo(hil.CAPS)
                if baud == accepted:
                    probe.check_rates(caps, baud)
                else:
                    with self.assertRaisesRegex(RuntimeError, "outside RATES"):
                        probe.check_rates(caps, baud)
                self.assertFalse(dev.steps)

    def test_bad_rates_prevent_start(self):
        def descriptor(*rates, low=10000, high=8000000, continuous=8000000):
            return struct.pack(f"<BBBBIII{len(rates)}I", 1, 6, 1, len(rates), low, high, continuous, *rates)

        valid = descriptor()
        for raw in (valid[:-1], valid + b"x", bytes([2]) + valid[1:], valid[:1] + b"x" + valid[2:],
                    valid[:2] + b"x" + valid[3:], descriptor(low=9999), descriptor(high=8000001),
                    descriptor(continuous=1), descriptor(continuous=8000001), descriptor(continuous=0),
                    descriptor(8000000, continuous=0), descriptor(10000, continuous=0),
                    descriptor(20000, 20000, 8000000, continuous=10000),
                    descriptor(10000, 8000000, continuous=10000),
                    descriptor(*range(10000, 10032), 8000000, continuous=0)):
            with self.subTest(raw=raw):
                dev = Device()
                dev.swo(hil.CAPS, 0, flags=0x80)
                dev.add(3, 17, struct.pack("<BI", 6, 0), raw)
                with self.assertRaisesRegex(RuntimeError, "RATES"):
                    hil.run(hil.Probe(dev), self.args)
                self.assertFalse(dev.steps)

    def test_rates_failure_no_fallback(self):
        def timeout():
            raise TimeoutError("RATES timeout")

        for status, stop in [(hil.BUSY, False), (2, False), (0, timeout)]:
            dev = Device()
            dev.swo(hil.CAPS, 0, flags=0x80)
            dev.add(3, 17, struct.pack("<BI", 6, 0), status=status, stop=stop)
            with self.assertRaisesRegex(RuntimeError, "status=|RATES timeout"):
                hil.run(hil.Probe(dev), self.args)
            self.assertFalse(dev.steps)

    def test_fail_closed(self):
        self.args.recover = True
        with patch.object(hil, "open_cdc") as cdc:
            for profile in range(256):
                if profile == 6:
                    continue
                dev = Device(profile)
                probe = hil.Probe(dev)
                with self.assertRaisesRegex(RuntimeError, "Refusing profile"):
                    hil.run(probe, self.args)
                self.assertFalse(probe.verified)
                self.assertFalse(dev.steps)
            cdc.assert_not_called()

    def test_bad_info(self):
        dev = Device()
        dev.steps.pop()
        dev.add(0, 11, b"", bytes([1, 6, 10, 0, 0]))
        with self.assertRaisesRegex(RuntimeError, "Malformed"):
            hil.run(hil.Probe(dev), self.args)

    def test_manual_recovery(self):
        self.args.recover = True
        dev = Device()
        dev.swo(0, 0)
        start = struct.pack("<BI", 1, 2000000)
        clock = struct.pack("<I", 1000000)
        dp = struct.pack("<B3xI", 1, 0x2ba01477)
        jtag = struct.pack("<II", 1, 1000000)
        dev.add(3, 17, start, status=4)
        dev.add(3, 1, clock, dp)
        dev.swo(1, 1)
        dev.add(0, 0x21, jtag, status=7)
        dev.add(3, 1, clock, dp)
        dev.swo(3, 1)
        dev.swo(2, 1, data=b"abc", stop=True)
        dev.swo(4, 2, 3, 5)
        dev.add(0, 0x21, jtag, status=7)
        dev.swo(3, 2, 3, 5)
        dev.swo(2, 2, 3, 2, b"def")
        dev.swo(2, 2, 6, 0, b"gh")
        dev.swo(2, 2, 8)
        dev.swo(5, 0, 8)
        dev.swo(0, 0)
        dev.add(3, 17, start, status=4)
        dev.add(3, 13, bytes([3]) + bytes(7), b"\x00")
        dev.add(0, 0x23, b"")
        dev.add(3, 1, clock, dp)
        dev.add(3, 6, clock + bytes([5, 0, 0, 0]), struct.pack("<I", 0x3ba00477))
        dev.add(3, 17, start, status=7)
        dev.add(0, 0x23, b"")
        dev.add(3, 1, clock, dp)
        dev.swo(0, 0)
        dev.swo(1, 1)
        dev.swo(5, 0)
        dev.swo(0, 0)
        with fake_serial() as port, patch("builtins.input"):
            hil.run(hil.Probe(dev), self.args)
        self.assertFalse(dev.steps)
        self.assertEqual(port.history, [True, False, True, False, False, "close"])
        self.assertIn("bytes=8 tail=5", self.out.getvalue())

    def test_fault_release(self):
        for offset, flags, message in [(1, 0, "Offset"), (0, 7, "flags")]:
            dev = Device()
            dev.swo(0, 0)
            dev.swo(1, 1)
            dev.swo(3, 1)
            dev.swo(2, 1, offset=offset, flags=flags)
            dev.swo(5, 0)
            with self.assertRaisesRegex(RuntimeError, message):
                hil.run(hil.Probe(dev), self.args)
            self.assertFalse(dev.steps)

    def test_long_run(self):
        dev = Device()
        self.args.seconds = 3600
        self.args.require_tail = False
        dev.swo(0, 0)
        dev.swo(1, 1)
        dev.swo(3, 1)
        dev.swo(2, 1, data=b"a")
        dev.swo(3, 1, 1)
        dev.swo(2, 1, 1, data=b"b")
        dev.swo(3, 1, 2)
        dev.swo(4, 2, 2)
        dev.swo(3, 2, 2)
        dev.swo(2, 2, 2)
        dev.swo(5, 0, 2)
        dev.swo(0, 0)
        with patch.object(hil.time, "monotonic", side_effect=[0, 0, 10, 11, 3599, 3600, 3600]):
            hil.run(hil.Probe(dev), self.args)
        self.assertFalse(dev.steps)

    def test_corrupt_tail(self):
        dev = Device()
        dev.swo(0, 0)
        dev.swo(1, 1)
        dev.swo(3, 1)
        dev.swo(2, 1, data=b"a", stop=True)
        dev.swo(4, 2, 1, 3)
        dev.swo(3, 2, 1, 3)
        dev.swo(2, 2, 1, 0, b"bc")
        dev.swo(5, 0)
        with self.assertRaisesRegex(RuntimeError, "Broken tail"):
            hil.run(hil.Probe(dev), self.args)
        self.assertFalse(dev.steps)

    def test_interrupt_windows(self):
        # START and STOP are in-flight when the signal is delivered. Finish
        # those exchanges, drain the tail, and never interrupt RELEASE.
        for phase in ("start", "tail", "release", "term", "quiet", "timed"):
            with self.subTest(phase=phase):
                dev = Device()
                self.args.seconds = 3600 if phase == "timed" else None
                self.args.require_tail = phase != "quiet"
                dev.swo(0, 0)
                dev.swo(1, 1, stop=phase == "start")
                offset = 0
                if phase != "start":
                    dev.swo(3, 1)
                    dev.swo(2, 1, data=b"abc")
                    offset = 3
                    stop = True
                    if phase == "term":
                        stop = lambda: signal.getsignal(signal.SIGTERM)(signal.SIGTERM, None)
                    dev.swo(2, 1, stop=stop, offset=offset)
                left = 0 if phase == "quiet" else 1
                dev.swo(4, 2, offset, left)
                dev.swo(3, 2, offset, left)
                if left:
                    dev.swo(2, 2, offset, data=b"d", stop=phase == "tail")
                dev.swo(2, 2, offset + left)
                dev.swo(5, 0, offset + left, stop=phase == "release")
                if phase == "quiet":
                    dev.swo(0, 0)
                    hil.run(hil.Probe(dev), self.args)
                elif phase == "timed":
                    with self.assertRaisesRegex(RuntimeError, "Timed run stopped early"):
                        hil.run(hil.Probe(dev), self.args)
                else:
                    with self.assertRaises(SystemExit) as result:
                        hil.run(hil.Probe(dev), self.args)
                    self.assertEqual(result.exception.code, 143 if phase == "term" else 130)
                self.assertFalse(dev.steps)

    def test_lost_usb(self):
        for phase in ("start", "read", "stop", "tail", "release", "tag", "timeout", "short"):
            with self.subTest(phase=phase):
                dev = Device()
                probe = hil.Probe(dev)
                dev.swo(0, 0)
                dev.swo(1, 1)
                if phase != "start":
                    dev.swo(3, 1)
                    dev.swo(2, 1, data=b"abc", stop=True)
                if phase in ("stop", "tail", "release"):
                    dev.swo(4, 2, 3, 1)
                if phase in ("tail", "release"):
                    dev.swo(3, 2, 3, 1)
                    dev.swo(2, 2, 3, data=b"d")
                if phase == "release":
                    dev.swo(2, 2, 4)
                    dev.swo(5, 0, 4)

                def read(*args, **kwargs):
                    if dev.steps:
                        return dev.raw
                    if phase == "tag":
                        return dev.raw[:2] + bytes(2) + dev.raw[4:]
                    if phase == "timeout":
                        raise TimeoutError("late USB reply")
                    if phase == "short":
                        return dev.raw[:5]
                    raise OSError("unplugged")

                dev.read = read
                with self.assertRaisesRegex(RuntimeError, "USB session lost"):
                    hil.run(probe, self.args)
                self.assertFalse(probe.verified)
                with self.assertRaisesRegex(RuntimeError, "not been confirmed"):
                    probe.swo(hil.CAPS)
                self.assertFalse(dev.steps)
                self.assertNotIn("RELEASE confirmed", self.out.getvalue())

    def test_malformed_start_resets_session(self):
        for payload in (b"", bytes(24), struct.pack("<BBBBIIIII", 1, 1, 0, 1, 0, 2000000, 0, 0, 8192)):
            dev = Device()
            dev.swo(0, 0)
            dev.add(3, 17, struct.pack("<BI", 1, 2000000), payload)
            dev.add(0, 9, b"")
            probe = hil.Probe(dev)
            with self.assertRaises((RuntimeError, struct.error)):
                hil.run(probe, self.args)
            self.assertFalse(probe.verified)
            self.assertFalse(dev.steps)

    def test_start_busy_does_not_reset(self):
        dev = Device()
        dev.swo(0, 0)
        dev.add(3, 17, struct.pack("<BI", 1, 2000000), status=4)
        with self.assertRaisesRegex(hil.FirmwareError, "status=0x4"):
            hil.run(hil.Probe(dev), self.args)
        self.assertFalse(dev.steps)

    def test_negative_test_acquired_uart(self):
        self.args.recover = True
        dev = Device()
        dev.swo(0, 0)
        dev.swo(1, 1)
        dev.add(0, 9, b"")
        with fake_serial() as port, self.assertRaisesRegex(hil.FirmwareError, "expected 0x4"):
            hil.run(hil.Probe(dev), self.args)
        self.assertFalse(dev.steps)
        self.assertEqual(port.history, [True, False, "close"])

    def test_sink_failure_and_failed_release(self):
        dev = Device()
        dev.swo(0, 0)
        dev.swo(1, 1)
        dev.swo(3, 1)
        dev.swo(2, 1, data=b"abc")
        dev.add(3, 17, struct.pack("<BI", 5, 42), status=3)
        dev.add(0, 9, b"")
        self.args.output = "mock.bin"
        output = Mock()
        output.write.side_effect = OSError("disk full")
        with patch("builtins.open", return_value=output), self.assertRaisesRegex(OSError, "disk full"):
            hil.run(hil.Probe(dev), self.args)
        output.close.assert_called_once()
        self.assertFalse(dev.steps)
        self.assertIn("SWO RELEASE failed", self.err.getvalue())

    def test_cdc_cleanup_on_error(self):
        for phase in ("prompt", "dtr", "serial", "swj", "interrupt"):
            with self.subTest(phase=phase):
                dev = Device()
                probe = hil.Probe(dev)
                probe.identify()
                dev.add(3, 17, struct.pack("<BI", 1, 2000000), status=4)
                if phase != "prompt":
                    dev.add(3, 13, bytes([3]) + bytes(7), b"" if phase == "swj" else b"\x00")
                    dev.add(0, 0x23, b"")
                with fake_serial() as port, patch("builtins.input") as prompt:
                    if phase == "prompt":
                        prompt.side_effect = lambda _: signal.raise_signal(signal.SIGINT)
                    if phase == "interrupt":
                        port.read = lambda n: (signal.raise_signal(signal.SIGINT) or b"")
                    if phase in ("dtr", "serial"):
                        port.fail_low = True
                    if phase == "serial":
                        port.read = Mock(side_effect=OSError("serial disconnected"))
                    expected = {"prompt": "130", "interrupt": "130", "dtr": "DTR failed",
                                "serial": "serial disconnected", "swj": "SWJ_PINS failed"}[phase]
                    with self.assertRaisesRegex((SystemExit, OSError, RuntimeError), expected):
                        with hil.interrupts() as signals, hil.open_cdc(self.args.serial, 115200) as opened:
                            hil.recover(probe, opened, self.args, 123, signals)
                    self.assertEqual(port.history[-2:], [False, "close"])
                    self.assertFalse(dev.steps)

    def test_disconnect_with_dtr_high(self):
        self.args.recover = True
        dev = Device()
        dev.swo(0, 0)
        dev.add(3, 17, struct.pack("<BI", 1, 2000000), status=4)
        dev.add(3, 1, struct.pack("<I", 1000000), struct.pack("<B3xI", 1, 0x2ba01477))
        dev.swo(1, 1)
        with fake_serial() as port:
            def unplug():
                port.fail_low = True
                raise OSError("USB device removed")

            dev.add(0, 0x21, struct.pack("<II", 1, 1000000), stop=unplug)
            probe = hil.Probe(dev)
            with self.assertRaisesRegex(RuntimeError, "USB device removed"):
                hil.run(probe, self.args)
        self.assertFalse(probe.verified)
        self.assertEqual(port.history, [True, False, True, False, "close"])
        self.assertIn("CDC DTR low failed", self.err.getvalue())
        self.assertNotIn("RELEASE confirmed", self.out.getvalue())

    def test_short_usb_write(self):
        dev = Device()
        probe = hil.Probe(dev)
        probe.identify()
        dev.write = Mock(return_value=4)
        dev.read = Mock()
        with self.assertRaisesRegex(RuntimeError, "Short USB write"):
            with probe.capture(2000000, 8192):
                self.fail("capture opened")
        self.assertFalse(probe.verified)
        dev.write.assert_called_once()
        dev.read.assert_not_called()

    def test_tag_wrap(self):
        dev = Device()
        probe = hil.Probe(dev)
        probe.tag = 65534
        probe.identify()
        self.assertEqual(probe.tag, 1)


if __name__ == "__main__":
    unittest.main()
