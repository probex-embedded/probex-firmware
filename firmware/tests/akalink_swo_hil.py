#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""akaLink Lite SWO hardware test. See docs/akalink-swo-hil.zh-CN.md before use."""
import argparse
import hashlib
import math
import re
import signal
import struct
import sys
import time
from contextlib import contextmanager, nullcontext
from typing import NamedTuple

VID, PID = 0x34B7, 0x8003
FRAME = struct.Struct("<BBHHBB")
HEADER = struct.Struct("<BBBBIIIII")
CAPS, START, READ, STATUS, STOP, RELEASE, RATES = range(7)
CAPS_RATES = 0x80
RATE_HEADER = struct.Struct("<BBBBIII")
BUSY, CONFLICT = 4, 7


class FirmwareError(RuntimeError):
    pass


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


@contextmanager
def on_exit(label, action):
    """A cleanup failure must not hide the operation that failed first."""
    try:
        yield
    except BaseException:
        try:
            action()
        except Exception as error:
            print(f"WARNING: {label} failed: {error}", file=sys.stderr)
        raise
    else:
        action()


class Interrupts:
    """Finish the in-flight USB exchange before acting on a signal."""
    stopping = False
    cancelled = None
    capturing = False
    prompting = False

    def handle(self, signum, _frame):
        if self.prompting:
            raise SystemExit(128 + signum)
        if signum != signal.SIGINT or not self.capturing or self.stopping:
            self.cancelled = signum
        self.stopping = True

    def check(self):
        if self.cancelled:
            raise SystemExit(128 + self.cancelled)

    def prompt(self, text):
        self.prompting = True
        try:
            self.check()
            input(text)
        finally:
            self.prompting = False


@contextmanager
def interrupts():
    state = Interrupts()
    previous = {}
    try:
        for sig in (signal.SIGINT, signal.SIGTERM):
            previous[sig] = signal.signal(sig, state.handle)
        yield state
        state.check()
    finally:
        for sig, handler in previous.items():
            signal.signal(sig, handler)


@contextmanager
def open_probe(serial):
    import usb.core
    import usb.util

    matches = [d for d in usb.core.find(find_all=True, idVendor=VID, idProduct=PID)
               if d.serial_number == serial]
    require(len(matches) == 1, f"Expected one exact match for {serial}, found {len(matches)}")
    dev = matches[0]
    with on_exit("USB disposal", lambda: usb.util.dispose_resources(dev)):
        require(dev.product == "ProbeX Lite", "Unexpected USB product")
        usb.util.claim_interface(dev, 0)
        yield Probe(dev)


class Reply(NamedTuple):
    version: int
    op: int
    flags: int
    state: int
    id: int
    baud: int
    offset: int
    remaining: int
    capacity: int
    data: bytes


class Probe:
    def __init__(self, dev):
        self.dev = dev
        self.tag = 0
        self.verified = False

    def _exchange(self, tunnel, opcode, body=b"", expected=0):
        self.tag = self.tag % 65535 + 1
        packet = FRAME.pack(tunnel, 0, self.tag, len(body), opcode, 0) + body
        try:
            require(self.dev.write(0x02, packet, timeout=2000) == len(packet), "Short USB write")
            raw = bytes(self.dev.read(0x81, 8192, timeout=2000))
            frame = FRAME.unpack_from(raw)
            status = frame[5]
            want = (tunnel, 5 if status else 1, self.tag, len(raw) - FRAME.size, opcode, status)
            require(frame == want, f"USB response {frame}, expected {want}")
        except (OSError, struct.error, RuntimeError) as error:
            # A timeout may leave an outstanding reply. Never send another
            # command on a stream whose framing or device identity is uncertain.
            self.verified = False
            raise RuntimeError(f"USB session lost at {tunnel:#x}/{opcode:#x} tag={self.tag}: {error}; "
                               "cleanup unconfirmed, reconnect and verify profile") from error
        if status != expected:
            error = FirmwareError(f"{tunnel:#x}/{opcode:#x} status={status:#x}, expected {expected:#x}")
            if not status:
                # Negative tests can unexpectedly acquire SWO or JTAG.
                with on_exit("session reset", self.reset_session):
                    raise error
            raise error
        return raw[FRAME.size:]

    def reset_session(self):
        if self.verified:
            try:
                self.request(0, 0x09)
                print("Requested protocol session reset", file=sys.stderr)
            finally:
                self.verified = False

    def release_debug(self):
        if self.verified:
            try:
                self.request(0, 0x23)
            except FirmwareError:
                with on_exit("session reset", self.reset_session):
                    raise

    def identify(self):
        self.verified = False
        hello = self._exchange(0, 1, struct.pack("<BBBH", 2, 2, 0, 8180))
        require(len(hello) == 13 and hello[0] == 2, "Invalid HELLO")
        info = self._exchange(0, 0x0B)
        require(len(info) >= 5 and info[0] == 1, "Invalid firmware info")
        require(info[1] == 6, f"Refusing profile {info[1]} (requires akaLink Lite profile 6)")
        end = 5 + sum(info[2:5])
        require(len(info) in (end, end + 3), "Malformed firmware info")
        self.verified = True
        print(f"{self.dev.serial_number} profile=6 firmware={info[5:end]!r}", flush=True)

    def request(self, tunnel, opcode, body=b"", expected=0):
        require(self.verified, "Profile 6 has not been confirmed")
        return self._exchange(tunnel, opcode, body, expected)

    def swo(self, op, arg=0):
        raw = self.request(3, 0x11, struct.pack("<BI", op, arg))
        r = Reply(*HEADER.unpack_from(raw), raw[HEADER.size:])
        require((r.version, r.op) == (1, op) and r.state <= 2, "Invalid SWO header")
        require(len(r.data) <= 4096 and (op == READ or not r.data), "Invalid SWO payload")
        require(r.capacity > 0 and r.remaining + len(r.data) <= r.capacity, "Invalid DMA counts")
        if op >= READ:
            require(r.id == arg, "Capture ID changed")
        return r

    def check_rates(self, caps, baud):
        if not caps.flags & CAPS_RATES:
            return
        raw = self.request(3, 0x11, struct.pack("<BI", RATES, 0))
        require(len(raw) >= RATE_HEADER.size, "Short RATES descriptor")
        version, op, encoding, count, low, high, continuous = RATE_HEADER.unpack_from(raw)
        require((version, op, encoding) == (1, RATES, 1), "Unsupported RATES descriptor")
        require(count <= 32 and len(raw) == RATE_HEADER.size + 4 * count, "Invalid RATES length")
        rates = struct.unpack_from(f"<{count}I", raw, RATE_HEADER.size)
        require(10000 <= low <= high == caps.baud and (not continuous or low <= continuous <= high),
                "Invalid RATES limits")
        require(continuous or (rates and rates[0] == low), "Missing RATES minimum")
        previous = continuous
        for rate in rates:
            require(previous < rate <= high and rate >= low, "Invalid RATES ordering")
            previous = rate
        require(previous == high, "Missing RATES maximum")
        print(f"RATES NRZ min={low} max={high} continuous_max={continuous} discrete={rates}")
        require(baud is None or low <= baud <= continuous or baud in rates, "Baud outside RATES")

    def release(self, capture_id):
        if not self.verified:
            return
        try:
            r = self.swo(RELEASE, capture_id)
            require(r.state == 0 and not r.remaining, "RELEASE failed")
        except Exception:
            with on_exit("session reset", self.reset_session):
                raise
        print("RELEASE confirmed", flush=True)

    @contextmanager
    def capture(self, baud, capacity):
        try:
            start = self.swo(START, baud)
            require(start.id, "Zero capture ID")
        except FirmwareError:
            raise
        except Exception:
            # A successful START with a malformed body has no trusted ID.
            with on_exit("session reset", self.reset_session):
                raise
        with on_exit("SWO RELEASE", lambda: self.release(start.id)):
            require(start.state == 1 and start.offset == 0 and not start.flags and
                    start.capacity == capacity and abs(start.baud - baud) * 50 <= baud,
                    "Invalid START or baud error above 2%")
            yield start

    def swd(self):
        ack, ident = struct.unpack("<B3xI", self.request(3, 1, struct.pack("<I", 1000000)))
        require(ack == 1 and ident & 1 and ident != 0xffffffff, "Bad SWD DPIDR")
        print(f"SWD DPIDR={ident:#010x}", flush=True)
        return ident

    def reject_jtag(self):
        self.request(0, 0x21, struct.pack("<II", 1, 1000000), CONFLICT)

    def reject_start(self, baud, expected):
        self.request(3, 0x11, struct.pack("<BI", START, baud), expected)


@contextmanager
def open_cdc(serial, baud):
    import serial as uart
    from serial.tools import list_ports

    ports = [p.device for p in list_ports.comports()
             if (p.vid, p.pid, p.serial_number) == (VID, PID, serial)]
    require(len(ports) == 1, f"Expected one matching CDC port, got {ports}")
    port = uart.Serial(ports[0], baud, timeout=0.2)
    with on_exit("CDC close", port.close), on_exit("CDC DTR low", lambda: setattr(port, "dtr", False)):
        port.dtr = True
        yield port


def recover(probe, port, args, dpidr, signals):
    time.sleep(0.05)
    signals.check()
    probe.reject_start(args.baud, BUSY)
    signals.prompt("Keep J103.13 connected. Start the target CDC marker stream, then press Enter: ")
    # SWJ_PINS with an empty select mask holds two-wire ownership for CDC.
    with on_exit("SWJ release", probe.release_debug):
        require(len(probe.request(3, 0x0D, bytes([3]) + bytes(7))) == 1, "SWJ_PINS failed")
        port.reset_input_buffer()
        data = bytearray()
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            signals.check()
            data.extend(port.read(256))
            if data.count(args.marker) >= 2:
                break
            del data[:-1024]
        require(data.count(args.marker) >= 2, "CDC marker missing")
        print("CDC RX marker verified")
        port.dtr = False
    signals.prompt("Stop the marker, restore target JTAG on the same pin, then press Enter: ")
    require(probe.swd() == dpidr, "SWD identity changed after CDC")
    signals.check()
    with on_exit("JTAG release", probe.release_debug):
        raw = probe.request(3, 6, struct.pack("<IB3x", 1000000, args.bypass_ir))
        ident, = struct.unpack("<I", raw)
        require(ident & 0xfff == 0x477, "Unexpected Arm JTAG IDCODE")
        signals.check()
        print(f"JTAG IDCODE={ident:#010x}")
        probe.reject_start(args.baud, CONFLICT)
    signals.check()
    require(probe.swd() == dpidr, "SWD identity changed after JTAG")
    # DTR is not exposed by GET_CDC_STATS. A new lease proves that
    # deasserting it and releasing JTAG actually made RX available.
    signals.check()
    caps = probe.swo(CAPS)
    require(caps.state == 0, "SWO still active after JTAG")
    probe.check_rates(caps, args.baud)
    signals.check()
    with probe.capture(args.baud, caps.capacity) as restart:
        require(restart.id != caps.id, "Capture ID reused after restart")
    require(probe.swo(CAPS).state == 0, "SWO restart cleanup failed")


def stream(probe, start, args, output, signals):
    total = 0
    digest = hashlib.sha256()
    begin = last_data = report = time.monotonic()
    max_idle = 0.0

    def checked(op, state):
        r = probe.swo(op, start.id)
        require(not r.flags, f"SWO flags={r.flags:#x} at byte {total}")
        require((r.state, r.baud, r.capacity) == (state, start.baud, start.capacity),
                "SWO state, baud or capacity changed")
        require(r.offset == (total & 0xffffffff), f"Offset {r.offset} at byte {total}")
        return r

    def consume(r):
        nonlocal total
        require(r.data or not r.remaining, "Empty READ with pending data")
        if output is not None:
            require(output.write(r.data) == len(r.data), "Short output write")
        digest.update(r.data)
        total += len(r.data)

    if not signals.stopping:
        checked(STATUS, 1)
    if not signals.stopping:
        signals.capturing = True
        print(f"READY baud={start.baud} capacity={start.capacity} Ctrl+C to STOP and drain", flush=True)
    while not signals.stopping:
        now = time.monotonic()
        if args.seconds and now - begin >= args.seconds:
            break
        r = checked(READ, 1)
        consume(r)
        now = time.monotonic()
        max_idle = max(max_idle, now - last_data)
        if r.data:
            last_data = now
        else:
            time.sleep(0.001)
        if not signals.stopping and now - report >= 10:
            checked(STATUS, 1)
            print(f"{now-begin:.1f}s bytes={total} idle={now-last_data:.3f}s", flush=True)
            report = now

    signals.capturing = False
    stop = checked(STOP, 2)
    elapsed = time.monotonic() - begin
    if args.recover and not signals.cancelled:
        probe.reject_jtag()
    left = stop.remaining
    require(checked(STATUS, 2).remaining == left, "Frozen tail changed")
    while left:
        r = checked(READ, 2)
        require(r.data and len(r.data) + r.remaining == left, "Broken tail accounting")
        consume(r)
        left = r.remaining
    end = checked(READ, 2)
    require(not end.data and not end.remaining, "Data after drain")
    print(f"STOP seconds={elapsed:.3f} bytes={total} tail={stop.remaining} max_idle={max_idle:.3f}s "
          f"sha256={digest.hexdigest()}", flush=True)
    signals.check()
    require(total >= args.min_bytes, f"Received {total} bytes, need at least {args.min_bytes}")
    require(not args.require_tail or stop.remaining, "Empty tail, repeat STOP during traffic")
    require(not args.max_idle or max_idle <= args.max_idle, "Continuous traffic stalled")
    require(not args.seconds or (not signals.stopping and elapsed >= args.seconds), "Timed run stopped early")


def run(probe, args):
    probe.identify()
    caps = probe.swo(CAPS)
    require(caps.state == 0 and caps.baud > 0, "SWO unavailable or busy")
    probe.check_rates(caps, args.baud)
    print(f"CAPS max_baud={caps.baud} ring={caps.capacity}")
    if args.baud is None:
        return
    require(args.baud <= caps.baud, "Baud exceeds CAPS")
    with interrupts() as signals:
        output = open(args.output, "xb") if args.output else None
        sink = on_exit("output close", output.close) if output else nullcontext()
        with sink, (open_cdc(args.serial, args.cdc_baud) if args.recover else nullcontext()) as port:
            signals.check()
            if port is not None:
                probe.reject_start(args.baud, BUSY)
                port.dtr = False
                time.sleep(0.05)
                signals.check()
                dpidr = probe.swd()
            signals.check()
            with probe.capture(args.baud, caps.capacity) as start:
                if port is not None and not signals.stopping:
                    port.dtr = True
                    probe.reject_jtag()
                    if not signals.stopping:
                        require(probe.swd() == dpidr, "SWD changed during capture")
                stream(probe, start, args, output, signals)
            signals.check()
            require(probe.swo(CAPS).state == 0, "SWO still active")
            signals.check()
            if port is not None:
                recover(probe, port, args, dpidr, signals)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True, help="exact PXLITE-XXXXXXXX")
    parser.add_argument("--baud", type=int, help="omit for profile and capability queries only")
    parser.add_argument("--seconds", type=float, help="default: stop manually with Ctrl+C")
    parser.add_argument("--max-idle", type=float, help="fail if traffic pauses longer than this many seconds")
    parser.add_argument("--min-bytes", type=int, default=1, help="minimum bytes including tail")
    parser.add_argument("--require-tail", action="store_true")
    parser.add_argument("--output", help="new raw file, never overwrite")
    parser.add_argument("--recover", action="store_true", help="interactive CDC, SWD and JTAG tests")
    parser.add_argument("--marker", type=bytes.fromhex, help="repeated CDC marker in hex, 4 to 64 bytes")
    parser.add_argument("--cdc-baud", type=int, default=115200)
    parser.add_argument("--bypass-ir", type=int, default=0, choices=range(29))
    args = parser.parse_args()
    if not re.fullmatch(r"PXLITE-[0-9A-F]{8}", args.serial):
        parser.error("exact uppercase Lite serial required")
    if args.min_bytes < 1:
        parser.error("--min-bytes must be positive")
    if args.baud is None and (args.min_bytes != 1 or args.recover or args.output or args.require_tail or
                              args.seconds is not None or args.max_idle is not None):
        parser.error("capture options require --baud")
    if args.baud is not None and not 10000 <= args.baud <= 0xffffffff:
        parser.error("baud must be >= 10000 and fit uint32 (subject to CAPS/RATES)")
    if any(v is not None and (not math.isfinite(v) or v <= 0) for v in (args.seconds, args.max_idle)):
        parser.error("time values must be finite and positive")
    if args.recover and (not args.marker or not 4 <= len(args.marker) <= 64 or args.cdc_baud <= 0):
        parser.error("--recover requires --marker and positive --cdc-baud")
    with open_probe(args.serial) as probe:
        run(probe, args)
    print("PASS")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
    except Exception as error:
        sys.exit(f"FAIL: {error}")
