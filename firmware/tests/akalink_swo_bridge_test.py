# SPDX-License-Identifier: BSD-3-Clause
"""Connect the HIL client to the host-built protocol engine over pipes."""
import argparse
from contextlib import contextmanager, redirect_stderr, redirect_stdout
from io import StringIO
from pathlib import Path
import signal
import struct
import subprocess
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from unittest.mock import patch

import akalink_swo_hil as hil

HELLO, INFO, RESET = "HELLO", "GET_FIRMWARE_INFO", "RESET_SESSION"
CONTROL = {1: HELLO, 0x0B: INFO, 9: RESET}
FIRST = [HELLO, INFO, hil.CAPS, hil.RATES, hil.START, hil.STATUS, hil.READ]
FROZEN = FIRST + [hil.STOP, hil.STATUS, hil.READ]
DRAINED = FROZEN + [hil.READ, hil.READ, hil.RELEASE]
DMA_ERROR = "SWO flags=0x4 at byte 0"
RELEASE_ERROR = "0x3/0x11 status=0x3, expected 0x0"
# Expected host error, complete command sequence, and verified output prefix.
CASES = {
    "normal": (None, DRAINED + [hil.CAPS], 8293),
    "short-tail": ("Received 8292 bytes, need at least 8293", DRAINED, 8292),
    "lost-byte": ("Broken tail accounting", FROZEN + [hil.READ, hil.RELEASE], 8192),
    "offset": ("Offset 4097 at byte 4096", FROZEN + [hil.RELEASE], 4096),
    "dma": (DMA_ERROR, FIRST + [hil.RELEASE], 0),
    "release": (RELEASE_ERROR, DRAINED + [RESET], 8293),
    "dma-release": (DMA_ERROR, FIRST + [hil.RELEASE, RESET], 0),
}

CDC_CASES = ["dtr-release", "dtr-reset", "disconnect-active", "disconnect-frozen"]


class Bridge:
    serial_number = "PXLITE-00000001"

    def __init__(self, process, mode, maximum):
        self.maximum = maximum
        self.process = process
        self.mode = mode
        self.commands = []
        self.nonces = []
        self.ids = []
        self.pending = False
        self.disconnect_next = False

    def event(self, code):
        if self.pending:
            raise AssertionError("Event during pending response")
        self.process.stdin.write(code)
        self.process.stdin.flush()
        if self.process.stdout.read(1) != code:
            raise AssertionError(f"Unconfirmed bridge event {code!r}")

    def write(self, ep, packet, timeout):
        if ep != 0x02 or len(packet) not in (8, 13) or self.pending:
            raise AssertionError(f"Unexpected request: {packet.hex()}")
        tunnel, _, _, _, opcode, _ = hil.FRAME.unpack_from(packet)
        if tunnel == 0:
            self.commands.append(CONTROL[opcode])
        elif (tunnel, opcode) == (3, 0x11):
            self.commands.append(packet[8])
        else:
            raise AssertionError(f"Unexpected tunnel/opcode: {tunnel}/{opcode}")
        if self.disconnect_next:
            self.disconnect_next = False
            self.event(b"D")
            raise OSError("simulated USB disconnect")
        self.pending = True
        self.process.stdin.write(b"F" + packet)
        self.process.stdin.flush()
        return len(packet)

    def read(self, ep, size, timeout):
        if ep != 0x81 or not self.pending:
            raise AssertionError("Unexpected IN endpoint")
        self.pending = False
        header = self.process.stdout.read(hil.FRAME.size)
        if len(header) != hil.FRAME.size:
            raise AssertionError("C bridge closed before replying")
        tunnel, _, _, length, opcode, status = hil.FRAME.unpack(header)
        body = self.process.stdout.read(length)
        if len(body) != length or len(header) + length > size:
            raise AssertionError("Invalid TX slot length")
        if not status and tunnel == 0:
            if opcode == 1:
                major, minor, options, limit, nonce, hz = struct.unpack("<BBBHII", body)
                if (major, minor, options, limit, hz) != (2, 0, 0, 8180, 1000000) or not nonce:
                    raise AssertionError(f"Invalid HELLO: {body.hex()}")
                self.nonces.append(nonce)
            elif opcode == 0x0B:
                if body[5 + body[2]:5 + body[2] + body[3]] != b"portable":
                    raise AssertionError("Expected firmware info from the portability build")
            elif opcode == 9 and body:
                raise AssertionError("Unexpected RESET_SESSION payload")
        elif not status and self.commands[-1] == hil.RATES:
            rates = [10000000] if self.maximum == 10000000 else []
            descriptor = struct.pack("<BBBBIII", 1, 6, 1, len(rates), 10000, self.maximum, 8000000)
            if body != descriptor + struct.pack(f"<{len(rates)}I", *rates):
                raise AssertionError(f"Unexpected RATES descriptor: {body.hex()}")
        elif not status:
            reply = hil.Reply(*hil.HEADER.unpack_from(body), body[hil.HEADER.size:])
            if reply.op == hil.START:
                self.ids.append(reply.id)
            tail = 4196 if self.mode == "short-tail" else 4197
            boundary = (0, 101) if self.mode in ("rates", *CDC_CASES) and len(self.ids) == 1 else (4096, tail)
            if reply.op == hil.STOP and (reply.offset, reply.remaining) != boundary:
                raise AssertionError(f"Unexpected STOP boundary: {reply}")
            if reply.op == hil.READ and reply.state == 1 and not reply.flags:
                # Ctrl+C while the first reply is still in flight.
                signal.raise_signal(signal.SIGINT)
        return header + body


@contextmanager
def engine(executable, mode, profile=6, maximum=8000000):
    with subprocess.Popen([executable, mode, str(profile)], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
        probe = hil.Probe(Bridge(proc, mode, maximum))
        yield probe
        proc.stdin.close()
        if proc.wait(timeout=5) != 0:
            raise AssertionError(f"C bridge failed: {mode}")


def capture(probe, mode, output):
    expected_error, commands, count = CASES[mode]
    args = SimpleNamespace(baud=probe.dev.maximum, output=output, recover=False, min_bytes=8293,
                           require_tail=True, max_idle=None, seconds=None)
    stdout, stderr = StringIO(), StringIO()
    before = len(probe.dev.commands)
    with redirect_stdout(stdout), redirect_stderr(stderr):
        try:
            hil.run(probe, args)
        except RuntimeError as error:
            if str(error) != expected_error:
                raise
        else:
            if expected_error is not None:
                raise AssertionError(f"{mode} went undetected")
    actual = probe.dev.commands[before:]
    if actual != commands:
        raise AssertionError(f"{mode}: unexpected commands {actual}")
    released = RESET not in commands
    if probe.verified != released or ("RELEASE confirmed" in stdout.getvalue()) != released:
        raise AssertionError(f"{mode}: incorrect release or session state")
    warnings = [] if released else ["Requested protocol session reset"]
    if mode == "dma-release":
        warnings.append(f"WARNING: SWO RELEASE failed: {RELEASE_ERROR}")
    if stderr.getvalue().splitlines() != warnings:
        raise AssertionError(f"{mode}: unexpected cleanup diagnostics {stderr.getvalue()!r}")
    expected = bytes(range(256)) * 32 + bytes(range(101))
    if output.read_bytes() != expected[:count]:
        raise AssertionError(f"{mode}: expected exactly {count} verified bytes")


def check_profiles(executable, output):
    # A zero board override selects the portability build's fallback profile 1.
    for profile in range(256):
        if profile == 6:
            continue
        with engine(executable, "normal", profile) as probe, redirect_stdout(StringIO()):
            try:
                with patch.object(hil, "open_cdc", side_effect=AssertionError("CDC before profile check")):
                    args = SimpleNamespace(baud=2000000, output=output, recover=True, serial=probe.dev.serial_number)
                    hil.run(probe, args)
            except RuntimeError as error:
                if str(error) != f"Refusing profile {profile or 1} (requires akaLink Lite profile 6)":
                    raise
            else:
                raise AssertionError(f"Accepted profile {profile}")
            if probe.verified or probe.dev.commands != [HELLO, INFO] or output.exists():
                raise AssertionError(f"Profile {profile} passed discovery")
    print("PASS SWO Python/C profiles: rejected all 255 non-Lite board settings before CAPS")


def exercise_cdc(probe, mode):
    dev = probe.dev
    probe.identify()
    dev.event(b"+")
    probe.reject_start(2000000, hil.BUSY)
    dev.event(b"-")
    disconnect = mode.startswith("disconnect")
    before = None
    try:
        with probe.capture(2000000, 8192) as start:
            dev.event(b"+")  # Defer DTR while SWO owns the pin.
            if probe.swo(hil.STATUS, start.id).state != 1:
                raise AssertionError("DTR interrupted capture")
            if mode in ("dtr-release", "disconnect-frozen"):
                stop = probe.swo(hil.STOP, start.id)
                if stop.state != 2 or stop.remaining != 101:
                    raise AssertionError("Missing frozen tail")
                dev.event(b"-")
                dev.event(b"+")
            if mode == "dtr-reset":
                probe.reset_session()
            elif disconnect:
                before = len(dev.commands)
                dev.disconnect_next = True
                probe.swo(hil.READ, start.id)
                raise AssertionError("USB disconnect went undetected")
            elif probe.swo(hil.READ, start.id).data != bytes(range(101)):
                raise AssertionError("DTR disturbed the frozen tail")
    except RuntimeError as error:
        if before is None or "simulated USB disconnect" not in str(error) or probe.verified:
            raise
        if dev.commands[before:] != [hil.READ]:
            raise AssertionError("Command sent after disconnect")
        dev.event(b"C")
    if mode != "dtr-release":
        probe._exchange(0, 0x0B, expected=3)
    if disconnect:
        dev.event(b"+")  # USB lost DTR. Only a fresh open may enable CDC.
    else:
        dev.event(b"P")  # RELEASE and RESET_SESSION preserve host DTR.
    if probe.verified:
        probe.reject_start(2000000, hil.BUSY)
    dev.event(b"-")


def check_rates(probe):
    probe.identify()
    caps = probe.swo(hil.CAPS)
    if caps.flags != 0x80 or caps.baud != probe.dev.maximum:
        raise AssertionError("Unexpected CAPS")
    # A v1 client ignores the new bit and can START immediately.
    with probe.capture(2000000, caps.capacity) as start:
        for state in (1, 2):
            if state == 2:
                probe.swo(hil.STOP, start.id)
            before = probe.swo(hil.STATUS, start.id)
            probe.check_rates(caps, probe.dev.maximum)
            probe.request(3, 0x11, struct.pack("<BI", 6, 1), expected=2)
            if before.state != state or before.flags or before != probe.swo(hil.STATUS, start.id):
                raise AssertionError("RATES changed capture state")
        if probe.swo(hil.READ, start.id).data != bytes(range(101)):
            raise AssertionError("RATES disturbed the frozen tail")
    if len(probe.dev.ids) != 1 or len(probe.dev.nonces) != 1:
        raise AssertionError("Unexpected restart")


def run_case(executable, mode, maximum):
    with TemporaryDirectory() as work:
        output = Path(work) / "swo.bin"
        if mode == "profiles":
            check_profiles(executable, output)
            return
        with engine(executable, mode, maximum=maximum) as probe:
            if mode == "rates":
                with redirect_stdout(StringIO()):
                    check_rates(probe)
                print("PASS SWO Python/C rates: legacy START, active and frozen queries, intact tail")
                return
            if mode in CDC_CASES:
                with redirect_stdout(StringIO()), redirect_stderr(StringIO()):
                    exercise_cdc(probe, mode)
            elif mode == "hello-active":
                with redirect_stdout(StringIO()):
                    probe.identify()
                    probe.swo(hil.START, 2000000)
            else:
                capture(probe, mode, output)
            if mode in ("release", "dma-release", "hello-active", *CDC_CASES):
                if mode in ("release", "dma-release"):
                    # A reset must revoke the old session before the next HELLO.
                    probe._exchange(0, 0x0B, expected=3)
                capture(probe, "normal", Path(work) / "retry.bin")
                if (len(probe.dev.nonces) != 2 or len(set(probe.dev.nonces)) != 2 or
                        len(probe.dev.ids) != 2 or len(set(probe.dev.ids)) != 2 or not all(probe.dev.ids)):
                    raise AssertionError("Reused session nonce or capture ID")
                result = "same-process recovery, new nonce and ID, 8293 bytes"
            else:
                result = CASES[mode][0] or "8293 bytes, 4197-byte tail"
    print(f"PASS SWO Python/C {mode}: {result}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", help="host-built C bridge")
    scenarios = [*CASES, "rates", "profiles", "hello-active", *CDC_CASES]
    parser.add_argument("--case", choices=["all", *scenarios], default="normal")
    parser.add_argument("--maximum", type=int, choices=(8000000, 10000000), default=8000000)
    options = parser.parse_args()
    print("Offline SWO integration (simulated USB endpoints and DMA)", flush=True)
    for scenario in (scenarios if options.case == "all" else [options.case]):
        run_case(options.executable, scenario, options.maximum)
