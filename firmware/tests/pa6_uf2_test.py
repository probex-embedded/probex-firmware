#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Execute both PA6 images. Model ROM flash calls, reset, clock and USB hardware."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
from unicorn import UC_HOOK_MEM_READ, Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_MEM_WRITE, UC_HOOK_CODE
from unicorn.arm_const import (UC_ARM_REG_SP, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_PRIMASK,
                               UC_CPU_ARM_CORTEX_M33)
from mcu_link_pa6_test import Probe, USB, VTOR, TIMER, EXIT

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "ports/lpc55s69/uf2"))
import pa6_uf2 as uf2

REQUEST = 0x20032fe0
PAIR = struct.pack("<II", 0x50585532, 0xafa7aacd)
AIRCR = 0xe000ed0c


def enter(build, speed, cancel):
    p = Probe(build)
    p.speed = speed
    p.interrupt(1 << 31, 1 << 26)
    p.poll()
    p.setup(0, 9, 1)
    p.transfer(1)
    p.poll()
    p.control(1, struct.pack("<BBBH", 2, 2, 0, 8180))
    meta = (build / "pa6-factory.bin").read_bytes()[0x8fe00:0x8fe10]
    p.cpu.mem_write(0x8fe00, meta)
    p.setup(0xc0, 0x53, 0x5041, 6, 16)
    assert p.control_in() == meta
    p.control(10, b"\1", status=13)
    p.transfer(4, struct.pack("<BBHHBBB", 0, 0, 3, 1, 10, 0, 2))
    p.poll()
    assert p.cpu.mem_read(REQUEST, 8) != PAIR
    if cancel:
        p.interrupt(1 << 31, 1 << 26)
        p.poll()
        assert p.cpu.mem_read(REQUEST, 8) != PAIR
        return
    assert p.transfer(3) == struct.pack("<BBHHBB", 0, 1, 3, 0, 10, 0)
    p.cpu.hook_add(UC_HOOK_MEM_WRITE, lambda c, *_: c.emu_stop(), begin=AIRCR, end=AIRCR)
    p.cpu.emu_start(p.sym["cpu0_poll"] | 1, EXIT, count=10000000)
    assert p.word(AIRCR) & 4 and not p.word(USB)
    assert p.cpu.mem_read(REQUEST, 8) == PAIR


class Loader(Probe):
    def __init__(self, build, image, requested, speed, boot=False):
        nm = subprocess.check_output(["arm-none-eabi-nm", build / "pa6-boot.elf"], text=True)
        self.sym = s = {name: int(addr, 16) for addr, _, name in
                        (row.split() for row in nm.splitlines() if len(row.split()) == 3)}
        # The model stubs clock setup and IAP. Check the actual linked loader.
        assert "BOARD_BootClockPLL100M" in s and "BOARD_BootClockPLL150M" not in s, \
            "PA6 loader must stay at 100 MHz for ROM erase/program"
        self.cpu = c = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        c.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M33)
        for base, size in [(0, 0xa0000), (0x20000000, 0x40000), (0x40000000, 0x110000),
                           (0xe0000000, 0x100000)]:
            c.mem_map(base, size)
        c.mem_write(0, image)
        c.mem_write(REQUEST, PAIR if requested else bytes(8))
        self.speed = speed
        self.blank = set(range(len(image), 0x90000, 512))
        c.emu_start(self.word(4), s["main"], count=1500000)
        assert c.reg_read(UC_ARM_REG_PC) == s["main"]
        self.put(s["SystemCoreClock"], 100000000)
        c.mem_write(s["uid_valid"], b"\1")
        c.mem_write(s["uid"], bytes(range(16)))
        c.mem_write(s["lpc55_init"], b"\x70\x47")
        for func in ("FLASH_Init", "FLASH_Erase", "FLASH_VerifyErase", "FLASH_Program",
                     "FLASH_Read", "probex_pal_usb_hw_init"):
            pc = s[func]
            c.mem_write(pc, b"\x70\x47")
            c.hook_add(UC_HOOK_CODE, self.rom, func, begin=pc, end=pc)
        c.hook_add(UC_HOOK_MEM_WRITE, lambda cpu, *_: cpu.emu_stop(), begin=AIRCR, end=AIRCR)
        c.emu_start(s["main"] | 1, self.word(0x10004) & ~1 if boot else EXIT,
                    count=90000000 if boot else 12000)
        assert c.mem_read(REQUEST, 8) == bytes(8)
        if boot:
            assert self.word(VTOR) == 0x10000 and c.reg_read(UC_ARM_REG_SP) == 0x20031800
            assert c.reg_read(UC_ARM_REG_PC) == (self.word(0x10004) & ~1)
            return
        self.foreground = c.context_save()
        assert self.word(USB) & 0x10000
        self.interrupt(1 << 31, 1 << 26)
        assert self.descriptor(0x100)[8:12] == struct.pack("<HH", uf2.VID, uf2.LOADER)
        assert self.descriptor(0x100)[12:14] == b"\x00\x02"
        assert self.descriptor(0x302)[2:].decode("utf-16-le") == uf2.PRODUCT[uf2.LOADER]
        uid = b"".join(bytes(range(i, i+4))[::-1] for i in range(0, 16, 4))
        assert self.descriptor(0x303)[2:].decode("utf-16-le") == "PXML-%08X" % uf2.zlib.crc32(uid)
        config = self.descriptor(0x200)
        self.mps = 512 if speed == 2 else 64
        assert len(config) == 32 and config[14:17] == bytes([8, 6, 80])
        assert config[22:24] == struct.pack("<H", self.mps)
        self.setup(0, 9, 1)
        assert self.transfer(1) == b""

    def rom(self, c, pc, size, name):
        config, addr, data, n = (c.reg_read(UC_ARM_REG_R0+i) for i in range(4))
        error = 0
        if name == "probex_pal_usb_hw_init":
            self.put(addr, USB)
        elif name == "FLASH_Init":
            c.mem_write(config, struct.pack("<IIII", 0, 0x9d800, 1, 512))
        else:
            assert 0x10000 <= addr < 0x90000 and addr % 512 == 0
            assert c.reg_read(UC_ARM_REG_PRIMASK)
            if name == "FLASH_Erase":
                assert data == 512
                c.mem_write(addr, bytes(512))
                self.blank.add(addr)
            elif name == "FLASH_VerifyErase":
                assert data == 512
                error = int(addr not in self.blank)
            elif name == "FLASH_Program":
                assert n == 512 and addr in self.blank
                self.blank.remove(addr)
                c.mem_write(addr, bytes(c.mem_read(data, n)))
            elif addr in self.blank:
                error = 1
            else:
                assert n == 512
                c.mem_write(data, bytes(c.mem_read(addr, n)))
        c.reg_write(UC_ARM_REG_R0, error)

    def deliver_mailbox(self):
        pass

    def scsi(self, lba, block=None, failed=False):
        cmd = struct.pack(">BBIBHB", 0x2a if block else 0x28, 0, lba, 0, 1, 0)
        cbw = struct.pack("<4sIIBBB16s", b"USBC", 17, 512, 0 if block else 128, 0, 10, cmd)
        self.transfer(4, cbw)
        result = b""
        for i in range(0, 512, self.mps):
            if block:
                self.transfer(4, block[i:i+self.mps])
            else:
                result += self.transfer(3)
        assert self.transfer(3) == struct.pack("<4sIIB", b"USBS", 17, 512 if failed else 0, int(failed))
        return result

    def send(self, block):
        self.setup(0x40, 0x52, 0x5041, 6, 512)
        for i in range(0, 512, 64):
            self.transfer(0, block[i:i+64])
        assert self.transfer(1) == b""

    def finish(self):
        self.cpu.context_restore(self.foreground)
        self.put(TIMER, 51000000)
        # The PHY disconnect is followed by a delay before SYSRESETREQ.
        self.cpu.hook_add(UC_HOOK_MEM_READ, lambda *_: self.put(TIMER, self.word(TIMER)+1000000),
                          begin=TIMER, end=TIMER)
        self.cpu.emu_start(self.cpu.reg_read(UC_ARM_REG_PC) | 1, EXIT, count=35000000)
        assert self.word(AIRCR) & 4
        return bytes(self.cpu.mem_read(0, 0x90000))


def flash_model(build):
    """Exercise cuts at every page erase and program, including the last app page."""
    source = Path(__file__).resolve().parent
    loader = source.parent / "ports/lpc55s69/uf2"
    factory = build / "pa6-factory.bin"
    with tempfile.TemporaryDirectory() as tmp:
        model = Path(tmp) / "flash"
        subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", loader, loader / "update.c", loader / "fat.c",
                        source / "pa6_uf2_flash.c", "-o", model], check=True)
        maximum = Path(tmp) / "maximum.uf2"
        image = (build / "probex-mcu-link-pa6.bin").read_bytes()
        maximum.write_bytes(uf2.encode(image.ljust(uf2.CAPACITY, b"X"))[0])
        for blob in (build / "pa6-app.uf2", maximum):
            subprocess.run([model, factory, blob, Path(tmp) / "disk.img"], check=True)


def test(build):
    factory = (build / "pa6-factory.bin").read_bytes()
    assert len(factory) == 0x90000 and uf2.CAPACITY == 0x7fe00
    Loader(build, factory, False, 2, True)
    # Extend the test image across the old boundary and reach the final page.
    full = factory[uf2.APP:0x8fe00]
    assert len(uf2.encode(full)[0]) == 2 * uf2.CAPACITY
    try:
        uf2.encode(full + b"x")
    except ValueError:
        pass
    else:
        raise AssertionError("oversized app accepted")
    for speed in (1, 2):
        enter(build, speed, True)
        enter(build, speed, False)
        print("PASS  ACK before reset, cancelled ACK, active manifest, speed", speed)
        p = Loader(build, factory, True, speed)
        loader_bytes = p.cpu.mem_read(0, 0x10000)  # Includes the emulated ROM call stubs.
        assert p.scsi(0)[510:] == b"\x55\xaa"
        assert b"INFO_UF2TXT" in p.scsi(129) and b"mcu_link_pa6" in p.scsi(133)
        p.scsi(129, bytes(512))
        # Both MSC and EP0 must update the application before reset.
        image = bytearray((build / "probex-mcu-link-pa6.bin").read_bytes())
        image[-1] ^= 0x80
        blob, meta = uf2.encode(bytes(image))
        p.setup(0x40, 0x51, 0x5041, 6)
        assert p.transfer(1) == b""
        for i in range(0, len(blob), 512):
            if speed == 1:
                p.scsi(134 + i//512, blob[i:i+512])
            else:
                p.send(blob[i:i+512])
        assert p.cpu.mem_read(0x10000, len(image)) == image
        assert 0x8fe00 in p.blank
        installed = p.finish()
        assert installed[0x8fe00:0x8fe10] == meta
        assert installed[:0x10000] == loader_bytes
        q = Loader(build, installed, False, speed, True)
        assert q.cpu.mem_read(0x10000, len(image)) == image
        assert q.cpu.mem_read(0x8fe00, 16) == meta and not q.blank
        print("PASS  MSC read, direct update, manifest, boot vectors, speed", speed)



def compatibility_test(build):
    boot = (build / "pa6-boot.bin").read_bytes()
    app = (build / "probex-mcu-link-pa6.bin").read_bytes()
    for binary, origin, limit in ((boot, 0, uf2.APP), (app, uf2.APP, uf2.CAPACITY)):
        uf2.check_vectors(binary, origin, limit)
        for field in range(0x1f0, 0x200, 4):
            wrong = bytearray(binary)
            wrong[field] ^= 1
            try:
                uf2.check_vectors(wrong, origin, limit)
            except ValueError as exc:
                assert "layout" in str(exc)
            else:
                raise AssertionError("Wrong PA6 role or layout accepted")

    factory = (build / "pa6-factory.bin").read_bytes()
    image = struct.pack("<II", 0x20031800, 0x10201) + app[8:512] + bytes(512)
    first, _ = uf2.encode(image)
    second, manifest = uf2.encode(image[:-1] + b"B")
    p = Loader(build, factory, True, 2)
    p.scsi(134, first[:512])
    p.scsi(135, first[512:1024])
    p.scsi(134, second[:512], failed=True)
    assert b"Different file" in p.scsi(133)

    # Reconnect before switching files. A complete file stays bound
    # during the short delay before the loader commits its manifest.
    p.interrupt(1 << 31, 1 << 26)
    p.descriptor(0x100)
    p.descriptor(0x200)
    p.setup(0, 9, 1)
    assert p.transfer(1) == b""
    for pos in range(0, len(second), 512):
        p.scsi(134 + pos // 512, second[pos:pos+512])
    p.scsi(134, first[:512], failed=True)
    assert p.finish()[0x8fe00:0x8fe10] == manifest
    print("PASS  image roles, file selection across reconnect and pending commit")


def host_test(build):
    """Connect the real CLI to virtual USB endpoints, never to the host bus."""
    from types import SimpleNamespace
    from unittest.mock import patch
    serial = "PXML-12345678"
    factory = (build / "pa6-factory.bin").read_bytes()
    blob = (build / "pa6-app.uf2").read_bytes()
    expected = uf2.validate(blob)

    class Device:
        bus, port_numbers, serial_number = 1, (3, 2), serial

        def __init__(self, pid):
            self.idProduct = pid
            self.bcdDevice = 0x0200
            self.product = uf2.PRODUCT[pid]
            if pid == uf2.LOADER:
                self.p = Loader(build, factory, True, 2)
            else:
                self.p = Probe(build)
                self.p.cpu.mem_write(0x8fe00, factory[0x8fe00:0x8fe10])
                self.p.speed = 2
                self.p.interrupt(1 << 31, 1 << 26)
                self.p.poll()
                self.p.setup(0, 9, 1)
                self.p.transfer(1)
                self.p.poll()

        def get_active_configuration(self):
            return 1

        def write(self, addr, data, timeout):
            assert addr == 2 and self.idProduct == uf2.NORMAL
            self.p.transfer(4, data)
            self.p.poll()
            return len(data)

        def read(self, addr, size, timeout):
            assert addr == 0x81
            return self.p.transfer(3)

        def ctrl_transfer(self, kind, req, value, index, data, timeout):
            n = data if isinstance(data, int) else len(data)
            self.p.setup(kind, req, value, index, n)
            if kind == 0xc0:
                return self.p.control_in()
            for i in range(0, n, 64):
                self.p.transfer(0, data[i:i+64])
            assert self.p.transfer(1) == b""
            return n

    first, loader, last = Device(uf2.NORMAL), Device(uf2.LOADER), Device(uf2.NORMAL)
    stray = SimpleNamespace(bus=1, port_numbers=(3, 1), idProduct=uf2.NORMAL, serial_number="PXML-00000000")
    devices = [first, loader, last]

    def dispose(dev):
        assert devices.pop(0) is dev
        if dev is loader:
            assert loader.p.finish()[0x8fe00:0x8fe10] == expected

    core = SimpleNamespace(find=lambda **_: [stray, devices[0]])
    util = SimpleNamespace(claim_interface=lambda d, n: None, dispose_resources=dispose)
    with patch.dict(sys.modules, {"usb": SimpleNamespace(util=util, core=core),
                                  "usb.util": util, "usb.core": core}):
        for invalid in (blob[:-512], bytes(len(blob)), blob[:37] + bytes([blob[37] ^ 1]) + blob[38:]):
            try:
                uf2.update(serial, invalid)
            except ValueError:
                pass
            else:
                raise AssertionError("Invalid image reached USB")
        uf2.update(serial, blob)
        assert not devices

        # Refuse a legacy loader before issuing BEGIN or any block.
        legacy = Device(uf2.LOADER)
        legacy.bcdDevice = 0x0100
        devices.append(legacy)
        try:
            uf2.update(serial, blob)
        except RuntimeError as exc:
            assert "loader 2.0" in str(exc)
        else:
            raise AssertionError("legacy loader accepted")
        assert not devices
    print("PASS  host update, preflight rejection, serial filtering and post-boot CRC check")


if __name__ == "__main__":
    compatibility_test(Path(sys.argv[1]))
    flash_model(Path(sys.argv[1]))
    test(Path(sys.argv[1]))
    host_test(Path(sys.argv[1]))
