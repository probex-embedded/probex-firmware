# SPDX-License-Identifier: BSD-3-Clause
"""USB -> CPU1 -> DPv3 wire vectors for the PA6 Fast GPIO image."""
from struct import pack

BASE = 0x123498765000
HZ = 1000000
DPACC, APACC = 10, 11
OK, WAIT, FAULT = 4, 1, 2  # JTAG-DP protocol v1
CSW, INC = 0xc2000042, 0xc2000052
MASK = 0xffffffff


def bits(value, width):
    return [(value >> i) & 1 for i in range(width)]


class Wire:
    """Build the expected pins and target responses independently of the BIN."""

    def __init__(self, probe, jtag=False, bypass=False):
        self.p = probe
        self.jtag = jtag
        self.bypass = bypass
        self.expected, self.samples = [], []
        self.jobs = self.merged = 0
        self.current_ir = DPACC

    def raw(self, ir, value, width, reply=0):
        prefix = [0, 2, 2, 0, 0] if ir else [0, 2, 0, 0]
        tx = bits(value, width)
        tx[-1] |= 2
        self.expected += prefix + tx + [2, 0]
        self.samples += [0]*len(prefix) + [v << 3 for v in bits(reply, width)] + [0, 0]
        self.jobs += 1

    def instruction(self, ir):
        if self.current_ir == ir:
            return
        self.current_ir = ir
        self.raw(True, ir | ~15, 4 + 5*self.bypass)

    def dr(self, request, value=0, result=0, ack=OK):
        width = 35 + self.bypass
        if self.bypass > 1:
            self.raw(False, (value << 3) | request, width, (result << 3) | ack)
            return
        tx = bits((value << 3) | request, width)
        tx[-1] |= 2
        self.expected += [2, 0, 0] + tx + [2, 0]
        self.samples += [0]*3 + [v << 3 for v in bits((result << 3) | ack, width)] + [0, 0]
        self.jobs += 1

    def swd(self, op, data, idle=8, ack=1):
        tx = self.p.swd_script([(op, data, ack)])
        extra = idle-1 if ack == 1 else 0
        self.expected += tx + [0]*extra
        self.samples += self.p.samples + [0]*extra

    def reg(self, op, value, fence=False):
        if self.jtag:
            if op & 1:
                self.instruction(APACC)
            payload = CSW if op == 3 and value == INC else 0
            self.dr(op >> 1, payload if op & 2 else value)
            if op & 1:
                self.instruction(DPACC)
            self.dr(7, result=value if op & 2 else 0)
        else:
            posted = op & 3 == 3
            self.swd(op, 0 if posted else value)
            if posted or fence:
                self.swd(14, value if posted else 0)

    def select(self, bank=0xdf0, overrun=False):
        for op, value in [(8, 0), (2, 0x2ba03477), (8, 1), (2, 48), (8, 5),
                          (4, BASE >> 32), (8, (BASE & MASK) | bank)]:
            self.reg(op, value)
        if not self.jtag:
            self.reg(6, int(overrun))

    def setup(self, long=True, require_long=False, overrun=False):
        self.select(overrun=overrun)
        self.reg(15, 0x24770011)
        self.reg(7, 2 if long else 0)
        self.reg(6, 0)
        if require_long and not long:
            return
        for op, value in [(8, (BASE & MASK) | 0xd00), (3, CSW), (6, 0),
                          (1, INC), (3, INC), (6, 0)]:
            self.reg(op, value)

    def high(self, value, actual=None):
        self.reg(9, value, fence=True)
        self.reg(11, value if actual is None else actual)
        self.reg(6, 0)

    def close(self):
        self.reg(1, CSW, fence=True)
        self.reg(6, 0)

    def window(self, address, data, write, wait=None, fault=None, sticky=False):
        if self.jtag:
            self.instruction(APACC)
            self.dr(2, address)
            first = 0
            for i, v in enumerate(data):
                op, word = (6, v) if write else (7, 0)
                if i == fault:
                    self.dr(op, word, ack=FAULT)
                    self.merged += i - i//8
                    return
                if i == wait:
                    self.dr(op, word, ack=WAIT)
                    self.merged += i - i//8
                    self.instruction(DPACC)
                    self.dr(7, result=data[i-1] if i and not write else 0)
                    self.reg(6, 0)
                    self.instruction(APACC)
                    first = i
                self.dr(op, word, result=data[i-1] if i != first and not write else 0)
            if self.bypass <= 1:
                self.merged += len(data)-first - (len(data)-first+7)//8
            self.instruction(DPACC)
            self.dr(7, result=0 if write else data[-1])
        else:
            self.swd(5, address, 1)
            for i, v in enumerate(data):
                op = 13 if write else 15
                word = v if write else (data[i-1] if i else 0)
                if i == fault:
                    self.swd(op, 0, ack=4)
                    return
                if i == wait:
                    self.swd(op, 0, ack=2)
                self.swd(op, word, 1)
            self.swd(14, 0 if write else data[-1], 8 if write else 1)
        self.reg(6, 0x20 if sticky else 0)

    def send(self, opcode, body, status=0):
        p = self.p
        p.trace, p.samples = [], self.samples
        reply = p.control(opcode, body, 3, status)
        if self.jtag:
            actual = [v for v, _ in p.trace]
            assert len(actual) == len(self.expected), (len(actual), len(self.expected))
            for i, (v, expected) in enumerate(zip(actual, self.expected)):
                assert v == expected, (i, v, expected)
            # A high-speed burst stops at every conditional DR boundary.
        else:
            # PA6 advertises no common idle credit across its packet paths.
            # A checked CFG read can reject a wide address (UNAVAILABLE).
            # It owns the same stop tail as a successful transfer.
            tail = [0] * 8 if self.expected and status in (0, 13) else []
            p.check_swd(self.expected + tail)
        return reply


def attach(p, bypass, hz, v1=True):
    w = Wire(p, True, bypass)
    w.instruction(14)
    w.raw(False, 0, 32 + bypass, 0x6ba00477)
    w.instruction(DPACC)
    w.dr(7, ack=OK if v1 else 2)
    w.dr(7, ack=OK if v1 else 2)
    chain = bytes([4] + [5]*bypass)
    assert w.send(12, pack("<IBBBB", hz, 0, 1, len(chain), 0)+chain) == pack("<I", 0x6ba00477)
    assert p.call("arm_jtag_uses_protocol_v1") == v1


def block(p, jtag, write, addr, count, bypass=False, hz=HZ, wide=False,
          wait=None, fault=None, sticky=False, mismatch=False, long=True):
    data = [0x87654321 ^ (i * 0x10301) for i in range(count)]
    payload = pack(f"<{count}I", *data)
    body = pack("<IIHBBQ", hz, addr & MASK, count, 0, 3 if wide else 1, BASE)
    if wide:
        body += pack("<I", addr >> 32)
    w = Wire(p, jtag, bypass)
    require_long = addr + count*4 > 1 << 32
    w.setup(long, require_long)
    error = 13 if require_long and not long else 0
    last_high = None
    offset = 0
    while offset < count and not error:
        upper, low = addr >> 32, addr & MASK
        if long and upper != last_high:
            w.high(upper, upper ^ 1 if mismatch else upper)
            last_high = upper
            if mismatch:
                error = 8
                break
        size = min(count-offset, (1024 - low%1024)//4)
        w.window(low, data[offset:offset+size], write, wait, fault, sticky)
        if fault is not None or sticky:
            error = 8
        addr += size*4
        offset += size
    # A failed transfer must not trigger speculative TAR_HIGH/CSW writes.
    if not error and (last_high or (long and addr == 1 << 32)):
        w.high(0)
    if not error:
        w.close()
    reply = w.send(4 if write else 3, body + (payload if write else b""), error)
    assert reply == (b"" if write or error else payload)
    return w.jobs


def reject_invalid(p):
    header = pack("<IIHBBQ", HZ, 0, 2, 0, 1, BASE)
    wide = pack("<IIHBBQI", HZ, 0xfffffffc, 2, 0, 3, BASE, MASK)
    for op, body, error in [
            (3, header[:-1], 9), (4, header + bytes(4), 9),
            (3, header[:11] + bytes([3]) + header[12:], 9),
            (4, header[:11] + bytes([2]) + header[12:] + bytes(8), 2),
            (3, header[:10] + bytes([1]) + header[11:], 2),
            (4, header[:12] + pack("<Q", BASE+4) + bytes(8), 2),
            (3, header[:12] + pack("<Q", 1 << 52), 2),
            (3, wide[:8] + header[8:], 2), (4, wide + bytes(8), 2),
            (10, bytes([3]), 9)]:
        assert not Wire(p).send(op, body, error)
    print("PASS  APv2 malformed requests and 32/64-bit wrap rejected before any wire clocks")


def selection(p, jtag):
    # Same bank, then change only SELECT. New requests and AP writes
    # require fresh checks. A different upper address needs SELECT1.
    for entries in [
            [(BASE+0xdfc, 0x24770011, True), (BASE+0xdf4, 2, True), (BASE+0xd00, CSW, True)],
            [(BASE+0xd00, CSW, False), (BASE+0xd00, CSW, True), (BASE+0x100000d00, CSW, True)]]:
        w = Wire(p, jtag)
        body = pack("<IBBH", HZ, 4 if jtag else 3, 0, len(entries))
        response = pack("<HHI", len(entries), 0xffff, 0)
        previous = None
        for address, value, read in entries:
            bank = address & ~15
            if previous is None:
                w.select(bank & 0xfff)
            else:
                if bank >> 32 != previous >> 32:
                    w.reg(8, 5)
                    w.reg(4, bank >> 32)
                if bank != previous:
                    w.reg(8, bank & MASK)
                if not jtag:
                    w.reg(6, 0)
            w.reg((address & 12) | (3 if read else 1), value, fence=not read)
            w.reg(6, 0)
            previous = bank if read else None
            body += pack("<BBB3xQI", 8, 16, read, address, 0 if read else value)
            response += pack("<IQ", 1, value if read else 0)
        assert w.send(11, body) == response


def overrun_mode(p):
    # ORUNDETECT forces checked, individual transfers, including on WAIT.
    for write in (False, True):
        w = Wire(p)
        w.setup(long=False, overrun=True)
        words = [0xaaaaaaaa, 0xdeadbeef]
        for i, word in enumerate(words):
            w.reg(5, 4*i)
            w.reg(13 if write else 15, word, fence=write)
            w.reg(6, 1)
        w.close()
        payload = pack("<II", *words)
        body = pack("<IIHBBQ", HZ, 0, len(words), 0, 1, BASE)
        reply = w.send(4 if write else 3, body + (payload if write else b""))
        assert reply == (b"" if write else payload)
    w = Wire(p)
    w.setup(long=False, overrun=True)
    w.reg(5, 0)
    w.swd(15, 0, ack=2)
    w.expected[-8:-8] = [None] * 33
    w.samples[-8:-8] = [0] * 33
    w.reg(0, 0x1f)  # DAPABORT and sticky clear before restoring CSW
    w.close()
    assert not w.send(3, pack("<IIHBBQ", HZ, 0, 2, 0, 1, BASE), 4)
    print("PASS  APv2 SWD ORUNDETECT scalar reads/writes and WAIT data phase")


def terminal_wait(p):
    for hz in (HZ, p.rates[-1]):
        for write in (False, True):
            for abort_ok in (False, True):
                w = Wire(p)
                w.setup(long=False)
                w.swd(5, 0, 1)
                w.swd(13 if write else 15, 11 if write else 0, 1)
                for _ in range(8):
                    w.swd(13 if write else 15, 0, ack=2)
                w.swd(0, 0x1f, ack=1 if abort_ok else 4)
                if abort_ok:
                    w.close()
                body = pack("<IIHBBQ", hz, 0, 4, 0, 1, BASE)
                if write:
                    body += pack("<4I", 11, 22, 33, 44)
                assert not w.send(4 if write else 3, body, 4 if abort_ok else 8)
    print("PASS  APv2 terminal WAIT, no replay, CSW only after acknowledged DAPABORT")


def cancel_block(p, jtag):
    # Reset after some accepted writes and partway through a later data phase.
    if jtag:
        attach(p, False, HZ)
    w = Wire(p, jtag)
    w.setup()
    w.high(0)
    edge = len(w.expected) + (11 + 4*40 if jtag else 4*47) + 23
    w.window(0, list(range(8)), True)
    p.trace, p.samples = [], w.samples
    body = pack("<IIHBBQ8I", HZ, 0, 8, 0, 1, BASE, *range(8))
    p.transfer(4, pack("<BBHHBB", 3, 0, 7, len(body), 4, 0) + body)
    p.call("cpu0_poll")
    p.call("cpu1_poll", interrupt_at=edge)
    p.poll()
    assert len(p.trace) == edge and not p.dir & (7 | 1 << 19)
    p.descriptor(0x100)
    p.descriptor(0x200)
    p.setup(0, 9, 1)
    p.transfer(1)
    p.poll()
    assert p.control(1, pack("<BBBH", 2, 2, 0, 8180))[:2] == bytes([2, 0])


def recovery_reports(p):
    # Fail the second access in a homogeneous bank. A v2 request must
    # preserve the completed prefix even when the first SELECT was cached.
    for flags, version in ((0, 0), (0x80, 1), (0xc0, 2)):
        w = Wire(p)
        w.select()
        w.reg(15, 0x24770011)
        w.reg(6, 0)
        w.reg(6, 0)
        w.swd(7, 0, ack=4)
        body = pack("<IBBH", HZ, 3, flags, 2)
        for offset in (0xdfc, 0xdf4):
            body += pack("<BBB3xQI", 8, 16, 1, BASE + offset, 0)
        expected = pack("<HHBBHIQ", 1, 1, 4, int(bool(version)), 0, 1, 0x24770011)
        if version:
            expected += bytes([version, 6, 7, 4, 255, 8, 255, 0, 255, 0, 0, 0])
        reply = w.send(11, body, 8)
        assert reply == expected, (reply.hex(), expected.hex())
    print("PASS  APv2 legacy/v1/v2 fault receipt after cached bank read")


def check_rtt(p, jtag=False, bypass=False):
    """A real up-read and down-write through one APv2 window per command."""
    control, buffer = 0x20000000, 0x20001000
    for flags in (0x60, 0x40 if jtag else 0x20):
        body = pack("<IIHBBQ", control, HZ, 4, 0, flags, BASE)
        assert not Wire(p, jtag, bypass).send(8, body, 2)
    header = [0x47474553, 0x52205245, 0x5454, 0, 1, 1]  # SEGGER RTT
    for down in (False, True):
        descriptor = control + (48 if down else 24)
        ring = [0, buffer, 64, 0 if down else 4, 0, 0]
        data = [0x44434241]
        w = Wire(p, jtag, bypass)
        w.setup(long=False)
        w.window(control, header, False)
        w.window(descriptor, ring, False)
        w.window(buffer, data, down)
        w.window(control, header, False)
        w.window(descriptor, ring, False)
        w.window(descriptor + (12 if down else 16), [4], True)
        w.close()
        body = pack("<IIHBBQ", control, HZ, 4, 0, (0x20 if jtag else 0x40) | (0x80 if down else 0), BASE)
        reply = w.send(8, body + (b"ABCD" if down else b""))
        assert reply == pack("<HHII", 4, 0, 0 if down else 4, 4) + (b"" if down else b"ABCD")
    print("PASS ", "JTAG" if jtag else "SWD", "APv2 RTT up/down, payload, offsets and CSW restore")


def check_apv2(p):
    caps = p.control(10, tunnel=3)
    assert caps[:4] == bytes([1, 16, 0, 0])
    assert p.control(10, b"\x02", 3) == bytes([2, 16, 0x7f, 0])+caps[4:]
    assert int.from_bytes(caps[4:6], "little") & 0x420 == 0x420
    check_rtt(p)
    recovery_reports(p)
    reject_invalid(p)
    selection(p, False)
    overrun_mode(p)
    terminal_wait(p)
    block(p, False, True, 0xfffffffc, 1, hz=100000)
    block(p, False, False, 0x3fc, 4, hz=500000, long=False)
    for hz in p.rates[3:]:
        for write in (False, True):
            block(p, False, write, 0x3fc, 17, hz=hz, wait=4)
    if p.speed == 2:
        block(p, False, True, 0, 2040)
        block(p, False, False, 0x100000000, 2042, wide=True)
        print("PASS  APv2 SWD 2040-word write and 2042-word read across eight windows")
    cancel_block(p, False)
    for write in (False, True):
        block(p, False, write, 0x3f8, 20)
        block(p, False, write, 0xfffffff8, 19, wide=True)
        block(p, False, write, 0x2000, 16, wait=4)
    print("PASS  APv2 SWD reads/writes, 1 KiB and 4 GiB crossings, WAIT and CSW restore")
    block(p, False, True, 0x120000000, 4, wide=True, mismatch=True)
    block(p, False, True, 0xfffffff8, 4, wide=True, long=False)
    block(p, False, True, 0x100, 16, fault=3)
    block(p, False, False, 0x3f8, 20, sticky=True)
    for bypass in (False, True):
        attach(p, bypass, HZ)
        check_rtt(p, True, bypass)
        for write in (False, True):
            block(p, True, write, 0x3f8, 20, bypass)
            block(p, True, write, 0xfffffff8, 19, bypass, wide=True)
            block(p, True, write, 0x2000, 16, bypass, wait=4)
    print("PASS  APv2 JTAG-DP v1 reads/writes, 35/36 bits, WAIT and cross-window drain")
    attach(p, False, HZ)
    selection(p, True)
    print("PASS  APv2 SWD/JTAG SELECT1 reuse, bank changes, AP writes and request isolation")
    block(p, True, True, 0x120000000, 4, wide=True, mismatch=True)
    attach(p, True, HZ)
    block(p, True, True, 0x100, 16, True, fault=3)
    attach(p, False, HZ)
    block(p, True, False, 0x3f8, 20, sticky=True)
    print("PASS  APv2 TAR high mismatch, missing LA, FAULT stops writes and sticky errors stop reads")
    for hz in p.rates[3:]:
        attach(p, True, hz)
        for write in (False, True):
            block(p, True, write, 0x3fc, 17, True, hz=hz, wait=4)
    if p.fast:
        print("PASS  APv2 SWD and JTAG-DP, WAIT and 1 KiB split, rates", p.rates[3:])
    attach(p, 2, 500000)
    block(p, True, True, 0x3fc, 9, 2, hz=500000)
    block(p, True, False, 0x3fc, 9, 2, hz=500000)
    attach(p, False, 100000)
    block(p, True, True, 0xfffffffc, 1, hz=100000)
    attach(p, False, HZ, v1=False)
    assert not Wire(p, True).send(3, pack("<IIHBBQ", HZ, 0, 1, 0, 1, BASE), 13)
    if p.speed == 1:
        attach(p, True, HZ)
        block(p, True, True, 0xfffffff0, 2039, True, wide=True)
        block(p, True, False, 0, 2042, True)
        print("PASS  APv2 JTAG 2039-word wide write and 2042-word read across eight or more windows")
    cancel_block(p, True)
    print("PASS  APv2 100/500/1000 kHz settings, three TAPs and USB reset during SWD/JTAG writes")
