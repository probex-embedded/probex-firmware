#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Run the PA6 release binary offline. Model GPIO and USB packets, not real time or PHYs."""
from pathlib import Path
import ctypes
import struct
import subprocess
import sys

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE
from unicorn import UC_PROT_ALL, UC_HOOK_CODE
from unicorn.arm_const import (UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_PRIMASK,
                               UC_CPU_ARM_CORTEX_M33)

GPIO, USB, DPRAM, TIMER = 0x4008C000, 0x40094000, 0x40100000, 0x40008008
UART, MAILBOX, SYSCON_S = 0x40086000, 0x4008b000, 0x50000000
VTOR, WWDT_FEED = 0xe000ed08, 0x4000c008
IOCON, PHY_RX = 0x40001000, 0x40038020
FORCE_FS, ENVADJ = 1 << 21, 7
BUF, EXIT = 0x20033000, 0x70000  # emulator scratch beyond SDK SRAM allocations
RATE_SLOT = 8000  # SRAMX overlay in wire.c
ACTIVE, STALL = 1 << 31, 1 << 29


def bits(value, count):
    return [(value >> n) & 1 for n in range(count)]


def check_core_boundary(build):
    attrs = subprocess.check_output(["arm-none-eabi-readelf", "-A", build / "probex.elf"], text=True)
    assert "v8-M.mainline" in attrs and "Tag_FP_arch" not in attrs and "Tag_DSP_extension" not in attrs
    # Catch any newly added direct endpoint/CDC access in the protocol,
    # stream or target paths, including commands not exercised below.
    objects = build / "CMakeFiles/probex.dir/src"
    debug = [obj for d in ("core", "jtag", "target", "protocol") for obj in (objects / d).rglob("*.obj")]
    assert debug
    undefined = subprocess.check_output(["arm-none-eabi-nm", "-u", *debug], text=True).split()
    direct = {s for s in undefined if s.startswith(("cdc_uart_bridge_", "probex_usb_", "usbd_"))}
    assert direct == {"probex_usb_protocol_reset_pending"}, direct
    assert {"pa6_rx_peek", "pa6_tx_submit", "pa6_usb_diagnostics", "pa6_uart_stats"} <= set(undefined)
    swd = subprocess.check_output(["arm-none-eabi-objdump", "-d", "--disassemble=swd_packet",
                                  build / "probex.elf"], text=True)
    assert "<swd_packet>:" in swd and "__parity" not in swd and "__popcount" not in swd
    if "pa6_images" in subprocess.check_output(["arm-none-eabi-nm", build / "probex.elf"], text=True):
        headers = subprocess.check_output(["arm-none-eabi-readelf", "-lW", build / "probex.elf"], text=True)
        loads = [line for line in headers.splitlines() if line.lstrip().startswith("LOAD ")]
        assert loads and all("RWE" not in line for line in loads), loads
        # On MCXN947 late sampling returned 0b100 instead of 0b001.
        # Require exactly one ALU instruction between the rising MPIN store
        # and each byte sample, including ACK, parity, and JTAG tails.
        import re
        for name in ("pa6", "k0", "k6", "k8", "k9", "k10", "k13", "k15", "k17"):
            for op, count in (("fast_rx", 32), ("fast_jtag", 8), ("jtag_drw", 40),
                              ("drw_read", 36), ("drw_write", 3)):
                code = subprocess.check_output(["arm-none-eabi-objdump", "-d", "--no-show-raw-insn",
                    "--disassemble=" + name + "_" + op, build / "probex.elf"], text=True)
                ops = re.findall(r"^\s*[0-9a-f]+:\s+(\w+)", code, re.M)
                samples = [i for i, insn in enumerate(ops) if insn == "ldrb"]
                assert len(samples) == count, (name, op, samples)
                for i in samples:
                    assert ops[i-2:i] == ["str", "lsrs" if op == "fast_jtag" else "orr"], (name, op, i)
        print("PASS  Arm GPIO kernels sample before high-phase delay")
        for cycles in (5, 6, 8, 9):
            code = subprocess.check_output(["arm-none-eabi-objdump", "-d", "--no-show-raw-insn",
                f"--disassemble=rv{cycles}_fast_jtag", build / "probex.elf"], text=True)
            ops = re.findall(r"^\s*[0-9a-f]+:\s+(\w+)", code, re.M)
            start = ops.index("str")
            samples = [i-start for i, insn in enumerate(ops) if insn == "ldrb"]
            if cycles <= 6:
                assert samples[:8] == [cycles*i+2 for i in range(8)]
                assert len(samples) == 9 and samples[-1] >= 8*cycles
            else:
                assert samples == [cycles*i-1 for i in range(1, 9)]
            assert ops.count("str") == 16
        print("PASS  RV JTAG sample offsets, final drain and clock count")
    print("PASS  inline SWD parity, no out-of-line parity or popcount helper")
    print("PASS  shared Armv8-M Mainline image, no FP/DSP requirement or direct engine USB/CDC access")


class Probe:
    def __init__(self, build, debug=True, vcom=True, stall_boot=False, usb_pll=None, stall_irq=False,
                 reference=False, stall_timer=False, revision=0):
        self.reference = reference
        self.rates = (100000, 500000, 1000000)
        metadata = build / "generated/probex_build_info.h"
        if not metadata.exists():
            metadata = build / "TESTS.txt"
        meta = metadata.read_text() if metadata.exists() else ""
        self.burst_hz = next((hz for hz in (30000000, 50000000)
                              if f"PROBER_FIRMWARE_JTAG_MAX_HZ {hz}U" in meta), 0)
        self.experimental = bool(self.burst_hz)
        self.fast = self.experimental or "PROBER_FIRMWARE_JTAG_MAX_HZ 4000000U" in meta
        if self.fast:
            self.rates += (2000000, 4000000)
        self.burst = self.experimental and revision & 15 == 1
        if self.burst:
            self.rates += (self.burst_hz,)
        self.hz = 150000000 if self.burst else 100000000
        self.stall_timer = stall_timer
        nm = subprocess.check_output(["arm-none-eabi-nm", str(build / "probex.elf")], text=True)
        self.sym = {name: int(addr, 16) for addr, _, name in
                    (row.split() for row in nm.splitlines() if len(row.split()) == 3)}
        # Select the 16-byte boot fault record, not the CDC channel fault flag.
        sized = subprocess.check_output(["arm-none-eabi-nm", "-S", str(build / "probex.elf")], text=True)
        self.sym["fault"], = [int(row[0], 16) for row in map(str.split, sized.splitlines())
                              if len(row) == 4 and row[3] == "fault" and int(row[1], 16) == 16]
        origin = self.sym["__Vectors"]
        assert origin in (0, 0x10000)
        image = (build / "probex-mcu-link-pa6.bin").read_bytes()
        self.cpu = cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        self.worker = worker = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        # Shared normal SRAM and peripheral registers, separate NVICs, VTORs,
        # registers and stacks. Keep USB controller and UART registers unmapped on CPU1.
        self.ram = ctypes.create_string_buffer(0x40000)
        self.io = ctypes.create_string_buffer(0x110000)
        for core in (cpu, worker):
            core.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M33)
            core.mem_map(0, 0xA0000)
            core.mem_write(origin, image)
            core.mem_map(0xE0000000, 0x100000)
            core.mem_map_ptr(0x20000000, 0x40000, UC_PROT_ALL, ctypes.addressof(self.ram))
        cpu.mem_map_ptr(0x40000000, 0x110000, UC_PROT_ALL, ctypes.addressof(self.io))
        cpu.mem_map(SYSCON_S, 0x1000)
        for start, size in ((IOCON, 4096), (TIMER - 8, 4096), (MAILBOX, 0x4000)):
            worker.mem_map_ptr(start, size, UC_PROT_ALL, ctypes.addressof(self.io) + start - 0x40000000)
        s = self.sym
        if "tx_bulk" in s:
            worker.mem_map_ptr(DPRAM, 0x4000, UC_PROT_ALL, ctypes.addressof(self.io) + 0x100000)
            def verify_bank(cpu, access, address, size, value, user):
                bank = self.word(s["building"])
                start = s["tx_bulk"] + 4160 * bank
                assert bank < 2 and size == 4 and not address % 4 and start+12 <= address < start+4160
                desc = self.word(s["list"] + 24)
                assert not desc & ACTIVE or start != DPRAM + (desc & 0x7ff)*64
            worker.hook_add(UC_HOOK_MEM_WRITE, verify_bank, begin=DPRAM, end=DPRAM + 0x3fff)
        self.gpio_fast = "pa6_fast_rx" in s
        if self.gpio_fast and self.burst:
            self.rates = (100000, 200000, 500000) + tuple(m*1000000 for m in
                (1, 2, 3, 4, 5, 6, 8, 9, 10, 12, 15, 18, 20, 25, 30))
        if self.gpio_fast:
            assert 0x04000000 == s["__fast_begin"] < s["__fast_end"] <= 0x04008000
            assert s["__HeapLimit"] <= s["cpu1_stack"] == 0x20024000
            assert s["cpu1_stack"] + 16384 <= s["__StackLimit"] == 0x2002d800
            assert s["gpio_in"] + 8192 <= DPRAM + 0x4000
            worker.mem_map(0x04000000, 32768)
            # CTIMER is a polled model. Count instructions separately in
            # the straight-line DRW guards and require the PIN readback.
            def drw_step(*_):
                self.drw_steps += 1
            assert s["__fast_end"] <= s["rate_slot"] <= 0x04008000 - RATE_SLOT
            worker.hook_add(UC_HOOK_CODE, drw_step, begin=s["rate_slot"], end=s["rate_slot"] + RATE_SLOT - 1)
            worker.hook_add(UC_HOOK_CODE, drw_step, begin=s["pa6_drw_read"], end=s["pa6_drw_end"]-1)
            worker.hook_add(UC_HOOK_MEM_READ, self.read, begin=GPIO+2, end=GPIO+3)
        assert self.word(origin) == s["__StackTop"] and self.word(origin + 4) == s["Reset_Handler"] | 1
        assert self.word(origin + 63 * 4) == s["USB1_IRQHandler"] | 1
        assert self.word(origin + 17 * 4) == s["DMA0_IRQHandler"] | 1
        assert not any(self.word(origin + offset) for offset in (0x20, 0x24, 0x28, 0x34))
        assert s["__DATA_END"] == origin + len(image) <= (0x4fe00 if origin else 0x72000)
        assert s["__StackTop"] - s["__StackLimit"] >= 16384 and s["__StackTop"] <= 0x20040000
        for name, size, align in [("list", 96, 256), ("packet", 6144, 64), ("setup", 8, 64)]:
            assert DPRAM <= s[name] <= DPRAM + 16384 - size and not s[name] % align
        assert s["__HeapLimit"] <= s["__StackLimit"] and s["__StackTop"] <= BUF <= 0x2003c000
        # Start at the reset vector with dirty SRAM. Check the real SDK copy/clear loops.
        cpu.mem_write(0x20000000, b"\xa5" * 0x33000)
        cpu.emu_start(self.word(origin + 4), s["main"], count=1000000)
        assert cpu.reg_read(UC_ARM_REG_PC) == s["main"]
        assert cpu.reg_read(UC_ARM_REG_SP) == s["__StackTop"]
        data = image[s["__etext"] - origin:]
        assert cpu.mem_read(s["__data_start__"], len(data)) == data
        bss = s["__bss_end__"] - s["__bss_start__"]
        assert cpu.mem_read(s["__bss_start__"], bss) == bytes(bss)
        # PLL lock, ROM calls and peripheral reset acknowledgements are not modeled.
        self.put(s["SystemCoreClock"], 100000000)
        self.put(0x40000ffc, revision)
        if "BOARD_BootClockPLL150M" in s:
            pll = s["BOARD_BootClockPLL150M"]
            cpu.mem_write(pll, b"\x70\x47")
            cpu.hook_add(UC_HOOK_CODE, lambda *_: self.put(s["SystemCoreClock"], 150000000),
                         begin=pll, end=pll)
        for key in ("BOARD_BootClockPLL100M", "RESET_PeripheralReset", "probex_pal_watchdog_start"):
            if usb_pll is not None and key == "probex_pal_watchdog_start":
                continue
            cpu.mem_write(s[key], b"\x70\x47")  # bx lr
        for key in ("FLASH_Init", "FFR_Init", "FFR_GetUUID"):
            cpu.mem_write(s[key], b"\x00\x20\x70\x47")  # ROM returns success
        cpu.mem_write(s["uid"], bytes(range(16)))
        cpu.mem_write(GPIO + 18, bytes([vcom]))
        cpu.mem_write(GPIO + 27, bytes([debug]))
        self.wch = None
        self.pin_reads = 0
        self.ticks = 0xfffffe00
        self.samples, self.trace = [], []
        self.dir = self.latch = 0
        self.stuck_low = 0
        self.u4_change = 0
        self.drw_steps = 0
        self.drw_guard = self.drw_checked = False
        self.falling = []
        self.booted = False
        self.stall_boot = stall_boot
        self.stall_irq = stall_irq
        self.kicks = []
        self.cpu_ctrl = []
        for core in (cpu, worker):
            core.hook_add(UC_HOOK_MEM_READ, self.read, begin=TIMER, end=TIMER)
            core.hook_add(UC_HOOK_MEM_READ, self.read, begin=GPIO + 0x2100, end=GPIO + 0x2100)
            core.hook_add(UC_HOOK_MEM_WRITE, self.write, begin=GPIO, end=GPIO + 0x2480)
            core.hook_add(UC_HOOK_MEM_WRITE, self.mailbox, begin=MAILBOX, end=MAILBOX + 0x18)
        cpu.hook_add(UC_HOOK_MEM_READ, self.read, begin=USB + 0x14, end=USB + 0x14)
        cpu.hook_add(UC_HOOK_MEM_READ, self.read, begin=UART + 0xff8, end=UART + 0xff8)
        cpu.hook_add(UC_HOOK_MEM_WRITE, lambda c, a, p, n, v, u: self.kicks.append(v),
                     begin=WWDT_FEED, end=WWDT_FEED)
        cpu.hook_add(UC_HOOK_MEM_WRITE, self.boot_worker, begin=SYSCON_S + 0x800, end=SYSCON_S + 0x800)
        self.skip_delay = 0
        cpu.hook_add(UC_HOOK_MEM_WRITE, self.skip, begin=USB+0x14, end=USB+0x14)
        if usb_pll is None:  # Detailed PAL and SDK startup run separately.
            cpu.mem_write(s["probex_pal_usb_hw_init"], b"\x01\x48\x08\x60\x70\x47\x00\xbf" + struct.pack("<I", USB))
        else:
            self.model_usb_pll(usb_pll)
        if stall_boot or stall_timer or stall_irq or usb_pll is False:
            def reset(c, a, p, n, v, u):
                assert v & 4
                c.emu_stop()
            cpu.hook_add(UC_HOOK_MEM_WRITE, reset, begin=0xe000ed0c, end=0xe000ed0c)
        cpu.emu_start(s["main"] | 1, s["cpu0_poll"], count=2500000)
        assert self.word(s["SystemCoreClock"]) == self.hz
        assert self.word(TIMER - 4) == 1 and self.word(TIMER + 4) == 0
        if usb_pll is not None:
            assert self.word(WWDT_FEED - 8) & 3 == 3 and self.word(WWDT_FEED - 4) == 2000000
            assert self.kicks == [0xaa, 0x55]
            self.kicks.clear()
        if stall_boot or stall_timer or stall_irq or usb_pll is False:
            cause = 0x43505531 if stall_boot or stall_timer else 0x4d424f58 if stall_irq else 0x55534232
            assert self.word(s["fault"]) == 0x50584654 and self.word(s["fault"] + 4) == cause
            assert cpu.mem_read(s["usb_ready"], 1) == b"\0" and not self.word(USB + 8)
            assert not self.dir & (7 | 1 << 19)
            print("PASS  %s timeout, safe pins, fault record and system reset before USB" %
                  ("CPU1 CTIMER" if stall_timer else "CPU1 startup" if stall_boot else
                   "MAILBOX IRQ" if stall_irq else "USB PHY PLL"))
            return
        assert cpu.reg_read(UC_ARM_REG_PC) == s["cpu0_poll"]
        assert self.cpu_ctrl == [0xc0c40028, 0xc0c40008]
        assert self.word(SYSCON_S + 0xfd4) & 4
        assert cpu.mem_read(s["usb_ready"], 1) == b"\1"
        if not reference:
            assert cpu.mem_read(s["irq_ready"], 1) == b"\1" and not self.word(MAILBOX)
        worker.emu_start(worker.reg_read(UC_ARM_REG_PC) | 1, s["cpu1_poll"], count=1000)
        assert worker.reg_read(UC_ARM_REG_PC) == s["cpu1_poll"]
        self.booted = True
        # CPU1 waits for a command's completion. Advance CPU0 independently
        # at that point, without replacing the firmware's client or broker.
        worker.hook_add(UC_HOOK_MEM_READ, self.service, begin=s["pa6_ipc"], end=s["pa6_ipc"])
        # I2C-capable pads need EGP=1 for GPIO electrical mode, OD=0.
        for pin in (13, 14):
            assert self.word(IOCON + 4*pin) & 0x430f == 0x4100, f"P0_{pin} EGP"
        assert self.latch & self.dir & (1 << 14)  # release U8, even with J5 closed
        assert not self.latch & (1 << 13 | 1 << 28)
        assert self.call("pa6_vcom_enabled") == vcom
        assert self.call("probex_board_debug_gpio_available") == debug
        assert bool(self.word(UART) & 1) == vcom
        assert self.word(IOCON + 4*25) & 0x13f == (0x101 if vcom else 0x120)
        self.call("cpu0_poll")
        assert not self.kicks
        self.call("cpu1_poll")
        self.call("cpu0_poll")
        self.call("cpu0_poll")
        assert self.kicks == [0xaa, 0x55], "both cores must progress before feeding WWDT"

    def boot_worker(self, cpu, access, addr, size, value, user):
        self.cpu_ctrl.append(value)
        if value & 0x20 or self.stall_boot:
            return
        worker, s = self.worker, self.sym
        vectors = self.word(SYSCON_S + 0x804)
        assert vectors == s["pa6_cpu1_vectors"] and not vectors % 512
        assert self.word(vectors + 4) == s["cpu1_entry"] | 1
        assert self.word(vectors + 4*(16+31)) == s["cpu1_mailbox"] | 1
        self.worker_sp = self.word(vectors)
        assert self.worker_sp == s["cpu1_stack"] + 16384 <= s["__StackLimit"]
        assert not self.worker_sp % 8
        worker.reg_write(UC_ARM_REG_SP, self.worker_sp)
        # Stop when CPU1 waits for the USB owner to finish initialization.
        hook = worker.hook_add(UC_HOOK_MEM_READ, lambda c, *_: c.emu_stop(),
                               begin=s["usb_ready"], end=s["usb_ready"])
        # Include SRAMX copy, byte-wise readback and the 18 rate images
        # copied and measured at boot. Hardware still has a 100 ms timeout.
        size = s["__fast_end"] - s["__fast_begin"] if self.gpio_fast else 0
        worker.emu_start(self.word(vectors + 4), EXIT, count=100000 + 160*size + (150 * RATE_SLOT if size else 0))
        worker.hook_del(hook)
        if self.stall_timer:
            assert worker.mem_read(s["cpu1_ready"], 1) == b"\0"
            return
        assert worker.mem_read(s["cpu1_ready"], 1) == b"\1" and self.word(VTOR) == s["__Vectors"]
        assert int.from_bytes(worker.mem_read(VTOR, 4), "little") == vectors
        if size:
            assert worker.mem_read(s["__fast_begin"], size) == worker.mem_read(s["__fast_flash"], size)
        assert int.from_bytes(worker.mem_read(0xe000e100, 4), "little") == 1 << 31
        assert not worker.reg_read(UC_ARM_REG_PRIMASK)

    def mailbox(self, cpu, access, addr, size, value, user):
        assert value in (1, 2)
        if cpu is self.cpu:
            assert addr == MAILBOX + 4, "LPC55S69 IRQ0 targets CPU1"
            self.put(MAILBOX, self.word(MAILBOX) | value)
            if value == 2 and not self.stall_irq:
                assert not self.booted and not self.word(USB + 8)
                assert not self.worker.reg_read(UC_ARM_REG_PRIMASK)
                self.deliver_mailbox()
        else:
            assert addr == MAILBOX + 8
            self.put(MAILBOX, self.word(MAILBOX) & ~value)

    def service(self, cpu, access, addr, size, value, user):
        if self.word(addr):
            self.call("cpu0_poll")
            assert not self.word(addr)

    def put(self, addr, word):
        self.cpu.mem_write(addr, struct.pack("<I", word & 0xffffffff))

    def word(self, addr):
        return int.from_bytes(self.cpu.mem_read(addr, 4), "little")

    def model_usb_pll(self, locks):
        pll = 0x400380a0
        self.pll_polls = 0

        def write(cpu, access, addr, size, value, user):
            if addr == pll + 4:
                self.put(pll, self.word(pll) | value)
            elif addr == pll + 8:
                self.put(pll, self.word(pll) & ~value)
            elif value & 0x10000:  # DEVCMDSTAT.DCON
                assert self.word(pll) & (1 << 31)
                assert self.word(0x400a3050) & 0x10000   # host PORTMODE.DEV_ENABLE
                assert self.word(0x40038034) & 0x18c000 == 0x18c000
                assert self.word(0x40038000) == 0

        def read(cpu, access, addr, size, value, user):
            if self.word(pll) & 0x40:
                assert self.word(pll) & 0x1e01040 == 0x1a01040  # /30, regulator, power, clocks
                assert self.word(0x40013020) & 0x800000        # crystal to USB PLL
                self.pll_polls += 1
                if locks and self.pll_polls == 5:
                    self.put(pll, self.word(pll) | (1 << 31))
                self.ticks += 100000

        self.put(0x40038000, 0xffffffff)
        self.cpu.hook_add(UC_HOOK_MEM_READ, read, begin=pll, end=pll)
        self.cpu.hook_add(UC_HOOK_MEM_WRITE, write, begin=pll+4, end=pll+8)
        self.cpu.hook_add(UC_HOOK_MEM_WRITE, write, begin=USB, end=USB)

    def skip(self, cpu, access, addr, size, value, user):
        if not value:
            return
        assert value.bit_count() == 1
        desc = self.sym["list"] + 8*(value.bit_length() - 1)
        if self.skip_delay in (0, -2):
            self.put(desc, self.word(desc) & ~ACTIVE)
        elif self.skip_delay > 0:
            def retire(*_):
                self.skip_delay -= 1
                if not self.skip_delay:
                    self.put(desc, self.word(desc) & ~ACTIVE)
                    cpu.hook_del(hook)
            hook = cpu.hook_add(UC_HOOK_MEM_READ, retire, begin=desc, end=desc)

    def read(self, cpu, access, addr, size, value, user):
        if addr == TIMER:
            if self.stall_timer and cpu is self.worker:
                self.put(TIMER, 0)
                return
            if ((self.stall_boot or self.stall_timer) and self.cpu_ctrl) or (self.stall_irq and self.word(MAILBOX)):
                self.ticks += 1000000
            else:
                self.ticks += 1 if self.ticks - self.u4_change < 12 else (self.wch.step if self.wch else 40)
            self.put(TIMER, self.ticks)
        elif addr == USB + 0x14:
            if self.skip_delay != -2:
                self.put(addr, 0)
        elif addr == UART + 0xff8:
            self.put(addr, self.word(addr) | 0x10)  # USARTPRESENT is read-only.
        else:
            if addr in (GPIO+2, GPIO+3):
                # A pipelined RV read before the next rising edge still
                # belongs to the previous bit. Its first sample is discarded.
                index = len(self.trace) - 1
                value = self.samples[index] if 0 <= index < len(self.samples) else 0
                cpu.mem_write(addr, bytes([(value >> (addr-GPIO)) & 1]))
                return
            if self.drw_guard and addr == GPIO + 0x2100:
                assert self.drw_steps >= (10 if self.latch & (1 << 28) else 5)
                self.drw_checked = True
            self.pin_reads += 1
            inputs = self.samples[len(self.trace)] if len(self.trace) < len(self.samples) else 0
            if self.wch:
                inputs = self.wch.inputs(self)
            self.put(addr, ((inputs & ~self.dir) | (self.latch & self.dir)) & ~self.stuck_low)

    def write(self, cpu, access, addr, size, value, user):
        off = addr - GPIO
        if self.booted and cpu is self.cpu:
            assert off in (0x2380, 0x2400) and value == 1 << 5, "CPU0 may only drive the LED"
        old, old_dir = self.latch, self.dir
        if off == 0x2380:
            if value & 4:
                assert self.latch & ~self.stuck_low & (1 << 28)
                assert self.drw_checked if self.drw_guard else self.ticks - self.u4_change >= 10
            if value & (1 << 19):
                assert self.latch & ~self.stuck_low & (1 << 13), "U7 is still driving the MCU side"
                assert not self.latch & (1 << 19), "nRESET must only drive low"
            self.dir |= value
        elif off == 0x2400:
            self.dir &= ~value
        elif off == 0x2200:
            self.latch |= value
        elif off == 0x2280:
            self.latch &= ~value
        elif off < 32:
            self.latch = (self.latch & ~(1 << off)) | ((value & 1) << off)
        elif off == 0x2180:
            mask = self.word(GPIO + 0x2080)
            assert mask & 0xfffffff8 == 0xfffffff8
            self.latch = (old & mask) | (value & ~mask)
            if self.latch & 1 and not old & 1:
                assert self.dir & 1 and bool(self.dir & 4) == bool(self.latch & (1 << 28))
                if self.drw_guard:
                    assert self.drw_steps >= 10
                    assert self.drw_checked
                self.trace.append(((self.latch >> 1) & 3, bool(self.dir & 4)))
        if (old ^ self.latch) & (1 << 28):
            assert not self.dir & 4, "U4 must switch while P0_2 is an input"
            self.u4_change = self.ticks
            self.drw_checked = False
            self.drw_steps = 0
            pc = cpu.reg_read(UC_ARM_REG_PC)
            self.drw_guard = self.gpio_fast and (
                self.sym["pa6_drw_read"] <= pc < self.sym["pa6_drw_end"] or
                self.sym["rate_slot"] <= pc < self.sym["rate_slot"] + RATE_SLOT)
        if old & 1 and not self.latch & 1 and self.dir & 1:
            if self.drw_guard:
                assert self.drw_steps >= 8 and self.drw_checked
            self.falling.append(bool(self.latch & (1 << 28)))
        if self.wch:
            self.wch.edge(self, old, old_dir)
        self.put(GPIO + 0x2000, self.dir)

    def call(self, name, *args, stack=None, interrupt_at=None, during_scan=None):
        host = name.startswith(("cpu0", "DMA0_IRQHandler", "probex_usb_", "cdc_uart_", "FLEXCOMM", "USB1", "pa6_vcom"))
        core = self.cpu if host else self.worker
        sp = (stack or (self.sym["__StackTop"] if host else self.worker_sp)) - 32
        core.reg_write(UC_ARM_REG_SP, sp)
        core.reg_write(UC_ARM_REG_LR, EXIT | 1)
        for i, v in enumerate(args):
            if i < 4:
                core.reg_write(UC_ARM_REG_R0 + i, v)
            else:
                self.put(sp + 4 * (i - 4), v)
        if interrupt_at:
            def stop_on_clock(cpu, *_):
                stop = interrupt_at() if callable(interrupt_at) else len(self.trace) == interrupt_at and self.latch & 1
                if stop:
                    cpu.emu_stop()
            if self.gpio_fast and self.burst and not callable(interrupt_at):
                hook = core.hook_add(UC_HOOK_MEM_WRITE, stop_on_clock, begin=GPIO+0x2180, end=GPIO+0x2180)
            else:
                hook = core.hook_add(UC_HOOK_MEM_READ, stop_on_clock, begin=TIMER, end=TIMER)
        # A full 8180-byte MEM_WRITE can clock eight complete TAR windows.
        budget = 16000000 if name == "cpu1_poll" else 1000000
        core.emu_start(self.sym[name] | 1, EXIT, count=budget)
        if interrupt_at:
            core.hook_del(hook)
            pc = core.reg_read(UC_ARM_REG_PC)
            assert pc != EXIT and not core.reg_read(UC_ARM_REG_PRIMASK)
            assert core is self.worker
            if during_scan:
                during_scan()
            else:
                self.interrupt(1 << 31, 1 << 26)
                assert not self.dir & (7 | 1 << 19)
            core.emu_start(pc | 1, EXIT, count=1000000)
        assert core.reg_read(UC_ARM_REG_PC) == EXIT, name
        return core.reg_read(UC_ARM_REG_R0)

    def swd_script(self, packets):
        # Derive the entire expected SWD stream from independent requests.
        # None denotes a released SWDIO. ACK and data are driven by our target.
        self.trace, self.samples, expected = [], [], []
        for request, data, *flags in packets:
            ack = flags[0] if flags else 1
            corrupt = len(flags) > 1 and flags[1]
            read = bool(request & 2)
            header = [1] + bits(request, 4) + [request.bit_count() & 1, 0, 1]
            sent = header + [None] * (4 if read else 5)
            received = [0] * 9 + bits(ack, 3) + ([] if read else [0])
            if ack == 1:
                payload = bits(data, 32) + [(data.bit_count() & 1) ^ corrupt]
                sent += [None] * 34 if read else payload
                received += payload + [0] if read else [0] * 33
            elif read:
                sent.append(None)
                received.append(0)
            idle = 8 if ack != 1 or corrupt else 1
            expected += sent + [0] * idle
            self.samples += [x << 2 for x in received] + [0] * idle
        return expected

    def check_swd(self, expected):
        actual = [v >> 1 if drive else None for v, drive in self.trace]
        assert len(actual) == len(expected), (len(actual), len(expected))
        for i, (a, b) in enumerate(zip(actual, expected)):
            assert a == b, (i, a, b)
        assert not self.latch & 1

    def count_io(self, baseline=False):
        # Compare only wire activity, never emulated time or throughput.
        # Optional baseline takes a previously packaged dual-core r3 image.
        def report(mode, expected, gpi=None):
            counts = len(self.trace), self.pin_reads
            if not baseline:
                assert counts == expected, (mode, counts)
            print(f"COUNT {'r3' if baseline else 'current'} {mode}: {counts[0]} clocks, {counts[1]} GPIO PIN reads")

        for write in (True, False):
            assert self.call("probex_swd_start", 1000000)
            mode = "write" if write else "read"
            self.trace = []
            self.pin_reads = 0
            self.samples = ([0]*9 + [4] + [0]*((54 if baseline else 47)-10))*16
            self.cpu.mem_write(BUF, bytes(64))
            src, dst = (BUF, 0) if write else (0, BUF)
            assert self.call("probex_swd_mem_ap_burst", 16, src, dst, BUF + 128)
            report("SWD DRW x16 " + mode, (752, 81 if write else 609), 80 if write else 592)
            assert self.call("probex_wire_arm_jtag_start", 1000000)
            self.dr_script(35, 0, [2]*16)
            self.pin_reads = 0
            assert self.call("probex_wire_arm_jtag_mem_batch", 0, 16, src, dst, 0, BUF+80) == 16
            report("JTAG-DP DRW x16 " + mode, (640, 48 if write else 528))
        assert self.call("probex_board_debug_pins_acquire", 1000000)
        self.dr_script(41, 0, [0]*16)
        self.pin_reads = 0
        for _ in range(16):
            assert self.call("scan_dmi_status", 2, 0xf0, 0) == 4
        report("DMI status x16", (736, 32))


    def field_boundaries(self, hz=1000000):
        # Test protocol edges independently of the worker layout. Values
        # alternate with the bit index so a one-clock slip is visible.
        src, dst = BUF + 1, BUF + 601
        assert self.call("probex_swd_start", hz)
        for n in (1, 2, 7, 8, 17, 31, 32, 33, 63, 64):
            value = 0xc6b19cd375120a8d & ((1 << n) - 1)
            self.trace = []
            assert self.call("probex_swd_sequence", n, 1, value & 0xffffffff, value >> 32, 0)
            assert [v >> 1 for v, drive in self.trace if drive] == bits(value, n)
            self.trace, self.samples = [], [b << 2 for b in bits(value, n)]
            assert self.call("probex_swd_sequence", n, 0, 0, 0, BUF)
            assert len(self.trace) == n and not any(d for _, d in self.trace)
            assert int.from_bytes(self.cpu.mem_read(BUF, 8), "little") == value
        # ORUN WAIT retains the data phase without retry. An invalid ACK
        # runs recovery clocks with SWDIO released, including for writes.
        for request in (0x1d, 0x12, 0xd, 2):
            ack = 2 if request & 16 else 7
            self.trace, self.samples = [], [0]*9 + [v << 2 for v in bits(ack, 3)]
            self.put(BUF, 0x80000000)
            assert self.call("probex_swd_exchange", request, BUF, BUF+4, 0)
            assert self.cpu.mem_read(BUF+4, 1)[0] == ack
            assert len(self.trace) == (54 if request & 16 else 110)
            assert self.word(BUF) == 0x80000000
            if ack == 7:
                # ADIv5/6 B4.2.5. Release through parity and turnaround,
                # then drive a 56-clock line reset and eight low idle clocks.
                assert not any(d for _, d in self.trace[8:46])
                assert self.trace[46:] == [(2, True)] * 56 + [(0, True)] * 8
            elif request == 0x1d:
                assert [v >> 1 for v, _ in self.trace[13:]] == bits(0x80000000, 32) + [1] + [0]*8
        assert self.call("probex_board_debug_pins_acquire", hz)
        for out in (7, 4, 1, 2, 0):
            self.samples = []
            assert self.call("probex_board_swj_pins", 1, out, 7, BUF)
            assert self.cpu.mem_read(BUF, 1)[0] & 7 == out
        for raw in (True, False):
            sizes = (*range(1, 34), 127, 128, 129, 255, 256, 257, 513, 639, 640, 641, 1279, 1280, 1281)
            for n in sizes:
                tx = bytes((i*13+57) & 255 for i in range((n*(1+raw)+7)//8))
                self.cpu.mem_write(src, tx)
                count = (n+7)//8
                self.cpu.mem_write(dst-1, b"!" * (count+2))
                rx = [(i*5 % 11) & 1 for i in range(n)]
                self.trace, self.samples = [], [b << 3 for b in rx]
                if raw:
                    assert self.call("probex_board_jtag_execute", src, dst, n, 50, hz)
                    expected = [(tx[i//4] >> (2*(i%4))) & 3 for i in range(n)]
                else:
                    assert self.call("probex_board_jtag_sequence", src, dst, n, 1, hz)
                    expected = [2 | ((tx[i//8] >> (i%8)) & 1) for i in range(n)]
                assert [v for v, _ in self.trace] == expected and not self.latch & 1
                packed = sum(bit << i for i, bit in enumerate(rx)).to_bytes(count, "little")
                assert self.cpu.mem_read(dst-1, count+2) == b"!" + packed + b"!"
        for idle in (30, 31, 32, 33, 287):
            self.dr_script(41, idle, [0x1faad123456])
            assert self.call("probex_board_jtag_scan_dr_41_idle", src, dst, idle, 50, hz)
            assert len(self.trace) == 46 + idle and self.trace[-idle:] == [(0, True)]*idle
            assert int.from_bytes(self.cpu.mem_read(dst, 6), "little") == 0x1faad123456
        print("PASS  1-64 bit SWD, ORUN/invalid ACK, SWJ pins, 1-1281 bit JTAG tails and long DMI idle")


    def rv_batch_test(self):
        self.speed = 2
        data, stream = BUF+1, BUF+128
        values = [0xdeadbeef, 0x80000001, 0x55aa55aa]
        raw = struct.pack("<3I", *values)
        for mhz in (15, 18, 20, 25, 30):
            assert self.call("debug_transport_configure", 1, mhz*1000000) == 0
            assert self.call("debug_transport_dmi_stream_bind", stream) == 0
            for idle in (0, 7, 12, 32, 33):
                for write in (False, True):
                    self.cpu.mem_write(data, raw if write else b"!"*12)
                    self.dr_script(41, idle, [values[0] << 2, values[1] << 2, 3])
                    got = self.call("probex_wire_jtag_sba_burst", data if write else 0,
                                    0 if write else data, 4, 0xf0, idle, stream, 0, 0)
                    assert (got, self.worker.reg_read(UC_ARM_REG_R1)) == (2, 3)
                    self.check_dr(41, idle, [(0xf0 << 32) | ((v << 2) | 2 if write else 1)
                                             for v in values])
                    assert self.cpu.mem_read(data, 12) == (raw if write else raw[:8]+b"!"*4)
        # At 30 MHz, exercise all seven address bits, the final drain,
        # and error termination at each position including the prime.
        lo, hi, out = BUF+256, BUF+272, BUF+288
        tx = [(a << 34) | 1 for a in (0, 0x7f, 0x55, 0x2a)] + [0]
        rx = [0] + [(a << 34) | (v << 2) for a, v in
                    zip((0x7f, 0x55, 0x2a, 1), (0, 0xffffffff, 0x80000001, 0x12345678))]
        self.cpu.mem_write(lo, struct.pack("<4I", *[v & 0xffffffff for v in tx[:-1]]))
        self.cpu.mem_write(hi, struct.pack("<4I", *[v >> 32 for v in tx[:-1]]))
        for stop in range(6):
            self.dr_script(41, 12, rx[:stop] + [3])
            self.cpu.mem_write(out, b"!"*32)
            assert self.call("dmi_job", stream, lo, hi, 4, 12, out) == (stop != 0)
            self.check_dr(41, 12, tx[:stop+1])
            expected = b"".join(struct.pack("<Q", v) for v in (rx[:stop]+[3])[1:5])
            assert self.cpu.mem_read(out, 32) == expected.ljust(32, b"!")
        words = [i * 0x1020304 for i in range(66)]
        self.dr_script(41, 12, [v << 2 for v in words] + [2])
        assert self.call("probex_wire_jtag_sba_burst", 0, BUF+513, 68, 0xf0, 12, stream, 0, 0) == 66
        assert self.worker.reg_read(UC_ARM_REG_R1) == 2
        self.check_dr(41, 12, [(0xf0 << 32) | 1]*67)
        assert self.cpu.mem_read(BUF+513, 264) == struct.pack("<66I", *words)
        # An asynchronous disconnect inside a group must not publish
        # the interrupted word or clock any later request.
        self.cpu.mem_write(data, b"!"*32)
        self.dr_script(41, 12, [v << 2 for v in words[:8]])
        assert self.call("probex_wire_jtag_sba_burst", 0, data, 8, 0xf0, 12, stream, 0, 0,
                         interrupt_at=3*58+12) == 3
        assert self.worker.reg_read(UC_ARM_REG_R1) == 4
        assert self.cpu.mem_read(data, 32) == struct.pack("<3I", *words[:3]).ljust(32, b"!")
        assert not self.dir & 7
        print("PASS  RV 41-bit batch, five rates, idle boundaries and BUSY prefix")

    def rv_phase_test(self):
        # Switch at identical rates. Check every suffix including the
        # pipelined last bit, with no extra TCK to drain it.
        for hz in (18000000, 20000000, 25000000, 30000000):
            for arm in (False, True, False):
                start = "probex_wire_arm_jtag_start" if arm else "probex_board_debug_pins_acquire"
                assert self.call(start, hz)
                for n in range(1, 17):
                    self.trace = []
                    self.samples = [v << 3 for v in bits(0xa6d5, n)]
                    self.cpu.mem_write(BUF, b"\xe4" * 4)
                    assert self.call("probex_board_jtag_execute", BUF, BUF+8, n, 0, hz)
                    assert self.trace == [(i % 4, True) for i in range(n)]
                    assert int.from_bytes(self.cpu.mem_read(BUF+8, (n+7)//8), "little") == 0xa6d5 % (1 << n)
            assert self.call("probex_swd_start", hz)
            self.trace, self.samples = [], [b << 2 for b in bits(0xa5, 8)]
            assert self.call("probex_swd_sequence", 8, 0, 0, 0, BUF)
            assert self.word(BUF) == 0xa5
        print("PASS  RV JTAG delayed TDO, 1..16-bit tails and same-rate Arm JTAG/SWD transitions")

    def gpio30_test(self):
        from random import Random
        # Check the actual linked Thumb code, including suffix entry addresses.
        assert self.gpio_fast and self.burst and not self.trace and not self.dir & 7
        for name in ("pa6_fast_tx", "pa6_fast_rx", "pa6_fast_jtag", "fast_packet", "swd_turn",
                     "fast_train", "pa6_drw_read", "pa6_drw_write", "arm_dap_memory", "tunnel_arm_handle"):
            assert self.sym["__fast_begin"] <= self.sym[name] < self.sym["__fast_end"]
        assert self.call("probex_swd_start", 30000000)
        rng = Random(947)
        for n in range(1, 33):
            word = rng.getrandbits(n)
            self.samples, self.trace = [], []
            assert self.call("probex_swd_sequence", n, 1, word, 0, 0)
            assert self.trace == [(bit << 1, True) for bit in bits(word, n)]
            self.samples, self.trace = [bit << 2 for bit in bits(word, n)], []
            assert self.call("probex_swd_sequence", n, 0, 0, 0, BUF)
            assert self.word(BUF) == word and len(self.trace) == n
        assert self.call("probex_board_debug_pins_acquire", 30000000)
        count = 32708
        symbols = rng.randbytes(count // 4)
        tdo = [rng.getrandbits(1) for _ in range(count)]
        self.samples, self.trace = [bit << 3 for bit in tdo], []
        src, dst = BUF+1, BUF+8193
        self.cpu.mem_write(src, symbols)
        self.cpu.mem_write(dst, b"!"*4090)
        assert self.call("probex_board_jtag_execute", src, dst, count, 3, 30000000)
        assert self.trace == [((symbols[i//4] >> (2*(i%4))) & 3, True) for i in range(count)]
        expected = bytes(sum(v << j for j, v in enumerate(tdo[i:i+8])) for i in range(0, count, 8))
        assert self.cpu.mem_read(dst, 4090) == expected + b"!"
        print("PASS  GPIO30 SRAMX, 1..32 SWD tails, all 32708 TDI/TMS/TDO bits and guard byte")

    def gpio_monitor_test(self):
        assert self.call("probex_swd_start", 30000000)
        expected = self.swd_script([(8, 0), (3, 0), (14, 0x52)])
        assert self.call("probex_swd_transaction", 0, 0, 1, 0, BUF)
        self.check_swd(expected)
        dst, count = BUF + 1, BUF + 2048
        # No access beyond the TAR window. Include posted stale words.
        expected = self.swd_script([(5, 0x200003fc), (15, 17), (14, 2), (5, 0x20000400),
                                    (15, 42), (15, 3), (14, 4), (6, 0)])
        assert self.call("pa6_swd_region", 0x200003fc, 3, dst)
        self.check_swd(expected)
        assert self.cpu.mem_read(dst, 12) == struct.pack("<III", 2, 3, 4)
        assert not self.call("pa6_swd_region", 0xfffffffc, 2, dst)
        # Short high-rate frames have no periodic DP drain. The whole
        # frame is withheld on a late sticky error or parity failure.
        for tail, ok in [([(14, 65), (6, 0)], True), ([(14, 65), (6, 0x20)], False)]:
            expected = self.swd_script([(15, i) for i in range(65)] + tail)
            self.put(count, 0)
            assert bool(self.call("pa6_swd_samples", dst, 65, 0, 0, self.ticks, 0, count)) == ok
            self.check_swd(expected)
            assert self.word(count) == (65 if ok else 0)
            if ok:
                assert [self.word(dst+12*i+8) for i in range(65)] == list(range(1,66))
        # Three TAR windows in caller order, including a repeated word.
        raw = struct.pack("<6I", 0x200003fc, 1, 0x20000400, 2, 0x200003fc, 1)
        self.cpu.mem_write(count, raw)
        packets = [(5, 0x200003fc), (15, 0), (14, 1), (5, 0x20000400), (15, 0, 2),
                   (15, 0), (15, 2), (14, 3), (5, 0x200003fc), (15, 0), (14, 4)]
        for status in (0, 0x20):
            expected = self.swd_script(packets + [(6, status)])
            assert bool(self.call("pa6_swd_regions", count, 3, dst)) == (status == 0)
            self.check_swd(expected)
            assert self.cpu.mem_read(dst, 16) == struct.pack("<4I", 1, 2, 3, 4)
        expected = self.swd_script(packets[:3] + [(5, 0x20000400, 4)])
        assert not self.call("pa6_swd_regions", count, 3, dst)
        self.check_swd(expected)
        print("PASS  ordered SWD regions, WAIT without replay, sticky and early FAULT")
        assert self.call("probex_swd_start", 4000000)
        expected = self.swd_script([(8, 0), (3, 0), (14, 0x52)])
        assert self.call("probex_swd_transaction", 0, 0, 1, 0, BUF)
        self.check_swd(expected)
        for last, completed in [([(15, 0, 4)], 64), ([(15, 0), (14, 65), (6, 0x20)], 64),
                                ([(15, 0, 2), (15, 99), (14, 65), (6, 0)], 65)]:
            packets = [(15, i) for i in range(64)] + [(14, 64), (6, 0)] + last
            expected = self.swd_script(packets)
            self.put(count, 0)
            self.ticks = 0xfffffff0
            self.u4_change = self.ticks - 40
            # The 64-bit timestamp is passed at an aligned stack offset.
            ok = self.call("pa6_swd_samples", dst, 65, 91, 0, self.ticks, 0, count)
            assert bool(ok) == (completed == 65) and self.word(count) == completed
            self.check_swd(expected)
            stamp = 0xfffffff0
            for i in range(completed):
                tick, value = struct.unpack("<QI", self.cpu.mem_read(dst + i*12, 12))
                assert tick >= stamp + (91 if i else 0) and value == i + 1
                stamp = tick
            assert stamp > 0xffffffff
        self.put(count, 0)
        self.swd_script([(15, 0)] * 3)
        self.speed = 2
        assert not self.call("pa6_swd_samples", dst, 3, 0, 0, 0, 0, count, interrupt_at=70)
        assert not self.word(count) and not self.dir & 7 and len(self.trace) == 70
        print("PASS  SWD monitor TAR wrap, 65 and 64+1 posted samples, timer wrap, WAIT, FAULT, sticky, cancel")

    def gpio_jtag_monitor_test(self):
        self.speed = 2
        dst = BUF + 1
        for hz in self.rates:
            assert self.call("probex_wire_arm_jtag_start", hz)
            self.trace = []
            self.samples = [8]*4 + [x << 3 for x in bits(0xa6bc0477, 32)] + [8]*2
            assert self.call("pa6_jtag_idcode", BUF)
            assert self.word(BUF) == 0xa6bc0477 and self.word(BUF+4) == 0
            assert [v for v, _ in self.trace] == [0, 2] + [0]*33 + [2, 2, 0]
            # Changing TDI and independent TDO on the TAR and DRW edges.
            for op in range(8):
                value = (0x80000001 ^ (op*0x1b638f1d)) & 0xffffffff
                reply = (0xc13579ab << 3) | op
                self.dr_script(35, 0, [reply])
                assert self.call("pa6_jtag_scan35", op, value, BUF)
                self.check_dr(35, 0, [(value << 3) | op])
                assert struct.unpack("<Q", self.cpu.mem_read(BUF, 8))[0] == reply
            for ack in (1, 2, 4):
                self.dr_script(35, 0, [2, 2 | (0x81cda537 << 3), ack | (0xfa8bcdef << 3)])
                # Nonzero TDO during TAP navigation must not leak into ACK or data.
                for edge in (0, 1, 2, 38, 39):
                    self.samples[edge::40] = [8]*3
                self.ticks = 0xfffffff0
                self.cpu.mem_write(dst, b"!"*36)
                assert bool(self.call("pa6_jtag_samples", dst, 3, 300, 0, self.ticks, 0)) == (ack == 2)
                self.check_dr(35, 0, [7]*3)
                assert self.word(dst+8) == 0x81cda537
                assert self.word(dst+20) == (0xfa8bcdef if ack == 2 else 0x21212121)
                assert self.word(dst+32) == 0x21212121
                if ack == 2:
                    stamps = [struct.unpack("<Q", self.cpu.mem_read(dst+12*i, 8))[0] for i in range(3)]
                    assert stamps[-1] > 0xffffffff and all(y-x >= 300 for x,y in zip(stamps, stamps[1:]))
        # A rejected scan cannot issue another DRW or store a stale word.
        for ack in (0, 1, 3, 4, 5, 6, 7):
            self.dr_script(35, 0, [ack | (0xffffffff << 3), 2, 2])
            self.cpu.mem_write(dst, b"!"*36)
            assert not self.call("pa6_jtag_samples", dst, 3, 0, 0, self.ticks, 0)
            self.check_dr(35, 0, [7])
            assert self.cpu.mem_read(dst, 36) == b"!"*36
        self.dr_script(35, 0, [2]*3)
        assert not self.call("pa6_jtag_samples", dst, 3, 0, 0, self.ticks, 0, interrupt_at=47)
        assert len(self.trace) == 47 and not self.dir & 7
        print("PASS  JTAG timed DRW, RTI, posted data, WAIT, bad ACK and mid-scan USB reset")

    def chained_drw_test(self):
        if not (self.gpio_fast and self.burst):
            return
        assert self.call("probex_swd_start", self.rates[-1])
        values = [0x01234567, 0xffffffff, 0x80000000, 0x12345670, 0, 1, 0x55aa55aa, 0x155aa5a5]
        raw = struct.pack("<8I", *values)
        for write in (True, False):
            req = 13 if write else 15
            packets = [(req, v) for v in values]
            src, dst = (BUF+1, 0) if write else (0, BUF+1)
            for index in range(len(values)):
                for error in ("wait", "fault", "exhausted", "parity"):
                    if error == "parity" and write:
                        continue
                    self.cpu.mem_write(BUF+1, raw if write else b"!"*32)
                    cases = {"wait": [(req, 0, 2)] + packets[index:],
                             "fault": [(req, 0, 4)],
                             "exhausted": [(req, 0, 2)]*8,
                             "parity": [(req, values[index], 1, True)]}
                    expected = self.swd_script(packets[:index] + cases[error])
                    ok = self.call("probex_swd_mem_ap_burst", 8, src, dst, BUF + 128)
                    assert bool(ok) == (error == "wait")
                    self.check_swd(expected)
                    if not write:
                        n = 32 if ok else 4*index
                        assert self.cpu.mem_read(dst, 32) == raw[:n] + b"!"*(32-n)
        print("PASS  chained DRW, 56 WAIT/retry/exhaustion/FAULT/parity cases at all 8 positions")
        # USB reset part way through the next header inside a combined TX.
        self.speed = 2
        self.swd_script([(13, v) for v in values])
        self.cpu.mem_write(BUF+1, raw)
        assert not self.call("probex_swd_mem_ap_burst", 8, BUF+1, 0, BUF + 128, interrupt_at=51)
        assert len(self.trace) == 51 and not self.dir & 7
        print("PASS  USB reset four clocks into chained header, no subsequent data")

    def swd_batch_test(self):
        data, result = BUF + 1, BUF + 128
        addr = 0x20008000
        values = [0x81234567, 0, 0xffffffff, 0x80000000]
        raw = struct.pack("<4I", *values)
        setup = [(8, 0), (3, 0xdeadbeef), (14, 0x52)]
        if self.gpio_fast and self.burst:
            # DeviceEn may lag DP power ACK on SWJ switching. Check status
            # before retrying CSW. A sticky error must stop before TAR.
            for sticky in (0, 0x20):
                packets = [(8, 0), (3, 0), (14, 0x12), (6, sticky)]
                if not sticky:
                    packets += [(3, 0), (14, 0x52), (5, addr), (15, 0)]
                    packets += [(15, x) for x in values[:-1]] + [(14, values[-1]), (6, 0)]
                expected = self.swd_script(packets)
                # Scalar CTRL/STAT ends with eight idle clocks.
                expected[4*47:4*47] = [0]*7
                self.samples[4*47:4*47] = [0]*7
                self.cpu.mem_write(data, b"!" * 16)
                if not sticky:
                    expected += [0] * 8
                status = self.call("arm_dap_memory", self.burst_hz, 0, addr, 4, 0, data, 0)
                self.check_swd(expected)
                assert status == (8 if sticky else 0)
                assert self.cpu.mem_read(data, 16) == (b"!" * 16 if sticky else raw)
            print("PASS  SWJ DeviceEn recovery and sticky error before TAR")
        for hz in self.rates:
            # The SELECT/CSW sequence is posted, as is each DRW read.
            for start, split in ((addr, 4), (addr + 1016, 2), (addr + 1020, 1)):
                for write in (False, True):
                    self.cpu.mem_write(data, raw if write else b"!" * len(raw))
                    packets = setup.copy()
                    windows = [(start, values[:split])]
                    if split < 4:
                        windows.append((start + 4*split, values[split:]))
                    for target, words in windows:
                        packets.append((5, target))
                        if write:
                            packets.extend((13, x) for x in words)
                        else:
                            packets += [(15, 0xbadbad)] + [(15, x) for x in words[:-1]] + [(14, words[-1])]
                    if write:
                        packets.append((14, 0))
                    packets.append((6, 0))
                    expected = self.swd_script(packets)
                    if not write and split != 4:  # final scalar CTRL/STAT after a split read
                        expected += [0]*7
                    expected += [0] * 8
                    status = self.call("arm_dap_memory", hz, 0, start, 4, data if write else 0, 0 if write else data, 0)
                    self.check_swd(expected)
                    assert status == 0 and self.cpu.mem_read(data, 16) == raw

            assert self.call("probex_swd_start", hz)
            # Retry only the WAITed packet. Never replay an accepted DRW.
            self.cpu.mem_write(data, raw)
            expected = self.swd_script([(13, values[0]), (13, 0, 2), (13, values[1]), (13, 0, 4)])
            assert not self.call("probex_swd_mem_ap_burst", 4, data, 0, BUF + 128)
            self.check_swd(expected)
            # The first bad word cannot leak into the caller's data buffer.
            self.cpu.mem_write(data, b"!" * 16)
            expected = self.swd_script([(15, values[0]), (15, values[1], 1, True)])
            assert not self.call("probex_swd_mem_ap_burst", 4, 0, data, BUF + 128)
            self.check_swd(expected)
            assert self.cpu.mem_read(data, 16) == raw[:4] + b"!" * 12
            expected = self.swd_script([(5, 0x10004), (3, 0x55), (14, values[0]), (6, 0)])
            assert self.call("probex_swd_transaction", 2, 0x10004, 1, 0, result)
            self.check_swd(expected)
            assert self.word(self.word(result)) == values[0] and not self.word(result + 4)
            self.trace = []
            assert not self.call("probex_swd_write_window", addr + 1020, 2, data)
            assert not self.trace
            # Short transactions stage results until the final sticky check.
            expected = self.swd_script(setup + [(5, addr), (15, 0), (14, 42), (6, 0x20)])
            self.cpu.mem_write(data, b"!" * 4)
            assert self.call("arm_dap_memory", hz, 0, addr, 1, 0, data, 0) != 0
            self.check_swd(expected)
            assert self.cpu.mem_read(data, 4) == b"!" * 4
        # One full 1 KiB auto-increment window, with no speculative extra DRW.
        values = [(i * 0x90047135) & 0xffffffff for i in range(256)]
        raw = struct.pack("<256I", *values)
        hz = 30000000 if self.gpio_fast and self.burst else 1000000
        assert self.call("probex_swd_start", hz)
        expected = self.swd_script([(5, addr), (15, 0)] + [(15, v) for v in values[:-1]] + [(14, values[-1])])
        assert self.call("probex_swd_rtt_read_burst", addr, 256, data)
        self.check_swd(expected)
        assert self.cpu.mem_read(data, 1024) == raw
        expected = self.swd_script([(5, addr)] + [(13, v) for v in values])
        assert self.call("probex_swd_write_window", addr, 256, data)
        self.check_swd(expected)
        # Interrupted during the second word: no later word may begin.
        self.speed = 2
        self.swd_script([(13, v) for v in values[:3]])
        assert not self.call("probex_swd_mem_ap_burst", 3, data, 0, BUF + 128, interrupt_at=47+24)
        assert len(self.trace) == 71 and not self.dir & 7
        print("PASS  256-word SWD read/write windows, no speculative access, mid-write USB reset")
        print("PASS  all SWD rates, unaligned data, posted AP, TAR splits, WAIT/FAULT, parity, BD1/BD0 and sticky status")

    def dr_script(self, width, idle, responses):
        self.trace, self.samples = [], []
        for i, response in enumerate(responses):
            gap = idle[i] if isinstance(idle, list) else idle
            self.samples += [0]*3 + [b << 3 for b in bits(response, width)] + [0]*(2 + gap)

    def check_dr(self, width, idle, requests):
        expected = []
        for i, request in enumerate(requests):
            gap = idle[i] if isinstance(idle, list) else idle
            field = bits(request, width)
            field[-1] |= 2
            expected += [2, 0, 0] + field + [2, 0] + [0]*gap
        assert [v for v, _ in self.trace] == expected
        assert not self.latch & 1

    def jtag_batch_test(self):
        data, ack, stream, epoch = BUF + 1, BUF + 80, BUF + 128, BUF + 200
        values = [0x81234567, 0x80000000, 0x12345678]
        raw = struct.pack("<3I", *values)
        for hz in self.rates:
            assert self.call("probex_wire_arm_jtag_start", hz)
            for ir in (10, 11):
                self.trace = []
                assert self.call("probex_arm_jtag_fast_ir", ir)
                assert [x for x, _ in self.trace] == [0, 2, 2, 0, 0] + bits(ir, 4) + [1]*4 + [3, 2, 0]
            if self.gpio_fast and self.burst:
                for ir in (8, 10, 11, 14):
                    self.trace = []
                    assert self.call("pa6_jtag_ir4", ir)
                    assert [x for x, _ in self.trace] == [0, 2, 2, 0, 0] + bits(ir, 3) + [3, 2, 0]
                self.dr_script(35, 0, [2, 2, 2])
                self.cpu.mem_write(data, raw)
                assert self.call("probex_wire_arm_jtag_mem_batch", 0, 3, data, 0, 0, ack) == 3
                self.check_dr(35, 0, [(v << 3) | 6 for v in values])
            for bypass in (0, 1):
                width = 35 + bypass
                self.cpu.mem_write(data, raw)
                self.dr_script(width, 3, [2, 2, 1])
                assert self.call("probex_wire_arm_jtag_mem_batch", bypass, 3, data, 0, 3, ack) == 2
                assert self.cpu.mem_read(ack, 1) == b"\1"
                self.check_dr(width, 3, [(v << 3) | 6 for v in values])
                self.cpu.mem_write(data, b"!" * 12)
                self.dr_script(width, 1, [2, (values[0] << 3) | 2, (values[1] << 3) | 2])
                assert self.call("probex_wire_arm_jtag_mem_batch", bypass, 3, 0, data, 1, ack) == 3
                self.check_dr(width, 1, [7]*3)
                assert self.cpu.mem_read(data, 12) == raw[:8] + b"!"*4
            assert self.call("debug_transport_configure", 1, hz) == 0
            assert self.call("debug_transport_dmi_stream_bind", stream) == 0
            high = 0x3c << 2
            self.put(epoch, 42)
            def burst(write, generation=42):
                low = self.call("probex_wire_jtag_sba_burst", data if write else 0, 0 if write else data,
                                3, high, 2, stream, epoch, generation)
                return low, self.worker.reg_read(UC_ARM_REG_R1)
            self.dr_script(41, 2, [v << 2 for v in values])
            assert burst(False, 41) == (0, 4) and not self.trace
            assert burst(False) == (3, 0) and self.cpu.mem_read(data, 12) == raw
            self.check_dr(41, 2, [(high << 32) | 1]*3)
            self.dr_script(41, 2, [0, 3, 0])
            assert burst(True) == (1, 3)
            self.check_dr(41, 2, [(high << 32) | (v << 2) | 2 for v in values[:2]])
            # Periodic sampling gets the previous read on each address
            # write. The final response belongs to the caller's drain.
            records, regions = BUF + 256, BUF + 320
            self.cpu.mem_write(regions, struct.pack("<IIII", 0x80000000, 1, 0x40000004, 1))
            self.cpu.mem_write(records, b"!"*32)
            self.dr_script(41, 2, [0, 0, values[0] << 2, 0, values[1] << 2, 0, values[2] << 2, 0])
            assert self.call("probex_wire_jtag_periodic_batch", stream, regions, 2, 2, 4, records, 16, 2, 2, 0, 0) == 4
            assert self.cpu.mem_read(records+8, 8) == raw[:8]
            assert self.cpu.mem_read(records+24, 8) == raw[8:] + b"!"*4
            scans = []
            for a in (0x80000000, 0x40000004):
                scans.extend([(0x39 << 34) | (a << 2) | 2, (0x3c << 34) | 1])
            self.check_dr(41, 2, scans*2)
            self.call("debug_transport_release")
            self.trace = []
            assert burst(True) == (0, 4) and not self.trace
        print("PASS  all JTAG rates, fast IR, 35/36-bit DRW, ACK/WAIT, 41-bit SBA read/write, busy, multi-region samples and revoked generation")


    def checked_burst_test(self):
        self.speed = 2
        data, ack, stream = BUF+1, BUF+96, BUF+128
        values = [0xf0000000 + i * 0x10101 for i in range(17)]
        raw = struct.pack("<17I", *values)
        assert self.call("probex_wire_arm_jtag_start", self.burst_hz if self.burst else 1000000)
        for width in (35, 36):
            for stop in (0, 4, 7, 8, 15, 17):
                for write in (False, True):
                    self.cpu.mem_write(data, raw if write else b"!"*68)
                    self.dr_script(width, 30, [(v << 3) | 2 for v in values[:stop]] + [1])
                    got = self.call("probex_wire_arm_jtag_mem_batch", width-35, 17,
                                    data if write else 0, 0 if write else data, 30, ack)
                    assert got == stop and self.cpu.mem_read(ack, 1)[0] == (2 if stop == 17 else 1)
                    tx = [(v << 3) | 6 if write else 7 for v in values[:stop+1]]
                    self.check_dr(width, 30, tx)
                    if not write:
                        expected = raw[4:stop*4]
                        assert self.cpu.mem_read(data, 68) == expected.ljust(68, b"!")
        assert self.call("debug_transport_configure", 1, self.burst_hz if self.burst else 1000000) == 0
        assert self.call("debug_transport_dmi_stream_bind", stream) == 0
        for write in (False, True):
            for stop, status in ((0, 2), (3, 3), (7, 3), (8, 2), (10, 1), (15, 3), (16, 0)):
                self.cpu.mem_write(data, raw if write else b"!"*68)
                self.dr_script(41, 2, [v << 2 for v in values[:stop]] + [status])
                got = self.call("probex_wire_jtag_sba_burst", data if write else 0, 0 if write else data,
                                16, 0xf0, 2, stream, 0, 0)
                assert (got, self.worker.reg_read(UC_ARM_REG_R1)) == (stop, status)
                tx = [(0x3c << 34) | ((v << 2) | 2 if write else 1) for v in values[:min(stop+1, 16)]]
                self.check_dr(41, 2, tx)
                if not write:
                    assert self.cpu.mem_read(data, 68) == raw[:stop*4].ljust(68, b"!")
        # An external generation gets a fresh check before every frame.
        self.put(ack, 13)
        self.dr_script(41, 0, [0]*8)
        assert self.call("probex_wire_jtag_sba_burst", data, 0, 8, 0xf0, 0, stream, ack, 13,
                         interrupt_at=9, during_scan=lambda: self.put(ack, 14)) == 1
        assert self.worker.reg_read(UC_ARM_REG_R1) == 4 and len(self.trace) == 46
        self.dr_script(41, 0, [0]*8)
        self.call("probex_wire_jtag_sba_burst", data, 0, 8, 0xf0, 0, stream, 0, 0, interrupt_at=3*46+12)
        assert self.worker.reg_read(UC_ARM_REG_R1) == 4 and len(self.trace) == 3*46+12
        assert not self.dir & 7
        print("PASS  guarded 35/36/41-bit reads and writes, first/middle/last errors, batch boundaries, generation and reset")

    def bind_dtm(self, hz=1000000):
        # Attach a discovered 7-bit DTM already in DMI/RTI, matching the
        # public riscv_dtm_info_t layout and riscv_dtm_context_t IR cache.
        assert self.call("debug_transport_configure", 1, self.burst_hz if self.burst else hz) == 0
        assert self.call("dtm_synchronize_transport", 0) == 0
        self.cpu.mem_write(self.sym["g_dtm"]+16, bytes([1, 1, 7, 1, 0, 0, 8, 0, 1, 0, 17, 0]))
        self.idle = {30000000: 6, 50000000: 14}[self.burst_hz] if self.burst else (6 if hz == 30000000 else 0)
        self.frame = 46 + self.idle
        assert self.call("dtm_dmi_additional_idle_cycles") == self.idle

    def progbuf_test(self, hz=1000000):
        self.bind_dtm(hz)
        data, polls, final = BUF+1, BUF+80, BUF+84
        words = [0x87654321, 0x55555555, 0xffffffff, 0x80000000, 0, 1, 2, 3]
        poll = (0x16 << 34) | 1
        for group in (1, 4):
            for write in (False, True):
                for busy, last, result in ((0, 0x44, 0), (1, 0x44, 0), (1, 4096, 5), (0, 0x200, 8)):
                    idle = 15
                    self.call("riscv_dtm_set_idle_override", idle+1-self.idle)
                    raw = struct.pack("<8I", *words)[:group*8]
                    self.cpu.mem_write(data, raw if write else b"!"*len(raw))
                    self.put(polls, 7)
                    self.put(final, 0)
                    tx, rx = [], []
                    for start in (0, group):
                        values = words[start:start+group]
                        tx += [((4+j) << 34) | ((v << 2) | 2 if write else 1) for j, v in enumerate(values)]
                        tx += [poll, 0]
                        rx += [0] + [v << 2 for v in values]
                        if start and busy:
                            rx += [4096 << 2, 0]
                            tx += [poll, 0]
                        rx += [(last if start else 0) << 2]
                    self.dr_script(41, idle, rx)
                    op = "write" if write else "read"
                    fn = "riscv_dtm_dmi_stream_" + op + ("32_polled" if group == 1 else "_data4_polled")
                    args = [4, data, 2, 0x16, 4096, 0x700, 2]
                    if group == 1:
                        args += [polls] if write else [polls, final]
                    else:
                        args += [1, 0, polls] if write else [1, 0, 0, polls]
                    got = self.call(fn, *args)
                    assert got == result, (fn, got, result)
                    self.check_dr(41, idle, tx)
                    assert self.word(polls) == 9+busy
                    if not write:
                        expected = raw[:group*4] if result else raw
                        assert self.cpu.mem_read(data, len(raw)) == expected.ljust(len(raw), b"!")
                        if group == 1: assert self.word(final) == last
        for pos in range(6):
            self.dr_script(41, 2, [0]*pos+[3])
            self.cpu.mem_write(data, b"!"*32)
            assert self.call("probex_board_jtag_progbuf_batch", 0, data, 8, 4, 2, 4,
                             BUF+96, BUF+100, final, polls)
            assert not self.word(BUF+96) and self.cpu.mem_read(BUF+100, 1) == bytes([3])
            assert len(self.trace) == (pos+1)*48 and self.cpu.mem_read(data, 32) == b"!"*32
        if hz == 30000000:
            # One extra status pair after BUSY, then extra idle only
            # on DATA3 of the second group, never on DATA0..2.
            gaps = [12]*14
            gaps[11] += 16
            tx = [((4+j) << 34) | 1 for j in range(4)] + [poll, 0]
            self.dr_script(41, gaps, [0] + [v << 2 for v in words[:4]] + [4096 << 2, 0, 0, 0] +
                           [v << 2 for v in words[4:]] + [0])
            assert self.call("probex_board_jtag_progbuf_batch", 0, data, 8, 4, 12, 4,
                             BUF+96, BUF+100, final, polls)
            self.check_dr(41, gaps, tx + [poll, 0] + tx)
            assert self.word(BUF+96) == 8 and self.word(polls) == 3
            assert self.cpu.mem_read(data, 32) == struct.pack("<8I", *words)
        print("PASS  DTM DATA0/DATA3 read and write, checked groups, BUSY polls, CMDERR, timeout and each DMI failure position")

    def register_test(self):
        self.bind_dtm()
        # Do not touch DATA0 until BUSY clears, even with a cached IR.
        value = 0xfedcba98
        poll, data = (0x16 << 34) | 1, (4 << 34) | 1
        command = (0x17 << 34) | (0x221001 << 2) | 2
        self.dr_script(41, self.idle, [0, 0, 0, 0, 4096 << 2, 0, 0, 0, value << 2])
        assert self.call("rd_abstract_read_register_raw", 0x1001, 4, BUF) == 0
        assert self.word(BUF) == value and self.word(BUF+4) == 0
        self.check_dr(41, self.idle, [poll, 0, command, poll, 0, poll, 0, data, 0])
        self.dr_script(41, self.idle, [0]*7)
        assert self.call("rd_abstract_write_register_raw", 0x1001, 4, value, 0, 0) == 0
        self.check_dr(41, self.idle, [poll, 0, (0x16 << 34) | (0x700 << 2) | 2,
                              (4 << 34) | (value << 2) | 2, command | (1 << 18), poll, 0])
        print("PASS  RV32 abstract register write, read after BUSY, command ordering and response data")

    def dmi_busy_test(self):
        self.bind_dtm()
        # BUSY during NOP means the write was submitted. The target
        # reports a healthy DTMCS after DMIRESET. Only NOP may follow.
        self.dr_script(41, self.idle, [0, 3])
        self.samples += [0]*(13+39+3) + [v << 3 for v in bits(0x1071, 32)]
        assert self.call("riscv_dtm_dmi_write", 0x10, 0x81765321, BUF) == 0
        assert self.cpu.mem_read(BUF, 1) == bytes(1)
        assert len(self.trace) == 244 + 3*self.idle
        assert [v & 1 for v, _ in self.trace[3:44]] == bits((0x10 << 34) | (0x81765321 << 2) | 2, 41)
        for start in (self.frame, 198 + 3*self.idle):
            assert [v & 1 for v, _ in self.trace[start+3:start+44]] == [0]*41
        print("PASS  BUSY during scalar write drain, DTMCS reset, NOP completion without replay")

    def dmi_job_test(self):
        self.bind_dtm()
        req, res = BUF+4, BUF+128
        for n in range(1, 5):
            tx, rx = [], [0]
            for j in range(n):
                reg, op, data = 4+j, 2 if j%2 else 1, (0x81234567+j) if j%2 else 0
                self.cpu.mem_write(req+12*j, struct.pack("<III", reg, data, op))
                tx.append((reg << 34) | (data << 2) | op)
                rx.append((0xff000001 + j) << 2)
            self.dr_script(41, self.idle, rx)
            assert self.call("riscv_dtm_dmi_job", req, n, res) == 0
            self.check_dr(41, self.idle, tx + [0])
            for j in range(n):
                assert self.word(res+8*j) == 0xff000001+j and self.cpu.mem_read(res+8*j+4, 1) == bytes(1)
        self.dr_script(41, self.idle, [0, 0, 3])
        assert self.call("riscv_dtm_dmi_job", req, 4, res) == 8
        assert self.cpu.mem_read(res+8+4, 1) == bytes([3])
        assert self.cpu.mem_read(res+16+4, 1) == bytes([0xff])
        for i, t in enumerate(tx[:3]):
            assert [v & 1 for v, _ in self.trace[i*self.frame+3:i*self.frame+44]] == bits(t, 41)
        print("PASS  DTM 1-4 request jobs, prime/drain alignment and no continuation after BUSY")

    def stream_test(self, hz=1000000):
        self.bind_dtm(hz)
        data, accepted = BUF+1, BUF+96
        values = [0x80000000 + i for i in range(16)]
        raw = struct.pack("<16I", *values)
        read, write = "riscv_dtm_dmi_stream_read32", "riscv_dtm_dmi_stream_write32_progress"
        if hz == 30000000:
            # SBA keeps one prefetched word for the final non-triggering read.
            # For 8..16 B the bulk NOP itself is still a protected response.
            for n in (1, 2, 3, 4):
                gaps = [self.idle] + [self.idle + 2]*min(n-1, 3) + [2 if n <= 3 else 0]
                self.dr_script(41, gaps, [0] + [v << 2 for v in values[:n]])
                assert self.call(read, 0x3c, data, n, 0) == 0
                self.check_dr(41, gaps, [(0x3c << 34) | 1]*n + [0])
                assert self.cpu.mem_read(data, n*4) == raw[:n*4]
        # First three protected reads have two extra clocks. The NOP
        # drains a pending result without launching another operation.
        read_gaps = [self.idle] + [self.idle + 2*int(self.burst or hz == 30000000)]*3 + [self.idle]*12 + [0]
        write_gaps = [self.idle]*16 + [0]
        self.dr_script(41, read_gaps, [0] + [v << 2 for v in values])
        assert self.call(read, 0x3c, data, 16, 0) == 0
        assert self.cpu.mem_read(data, 64) == raw
        self.check_dr(41, read_gaps, [(0x3c << 34) | 1]*16 + [0])
        self.dr_script(41, write_gaps, [0]*17)
        assert self.call(write, 0x3c, data, 16, accepted, 0) == 0 and self.word(accepted) == 16
        self.check_dr(41, write_gaps, [(0x3c << 34) | (v << 2) | 2 for v in values] + [0])
        self.dr_script(41, self.idle, [0]*5+[2])
        assert self.call(write, 0x3c, data, 16, accepted, 0) != 0
        assert self.word(accepted) == 4  # first ACK is the prime, not a write
        print("PASS  unaligned 16-word DTM SBA streams, first ACK, NOP drain, conservative write progress")

    def fixed_sample_test(self):
        self.bind_dtm()
        rd = self.sym["g_rd_debug"]
        self.put(rd, self.word(self.sym["g_dtm"]))
        self.put(rd+20, 8)
        self.cpu.mem_write(rd+24, bytes([1, 2, 1, 4, 8, 32, 7, 0]))
        for width in (1, 2, 4):
            access = (width.bit_length()-1) << 17
            initial = access | 1 << 20
            rx = [0, 1, 0, access, 0, 0, 0, initial, 0, 0, 11, 0, 22, 0, 33, initial, 0, initial, 0, 0, 0, access]
            gaps = [self.idle]*len(rx)
            gaps[15] = 0  # pipeline finish, NOP
            self.dr_script(41, gaps, [v << 2 for v in rx])
            assert self.call("riscv_debug_sample_memory_sba", 0x80000000, 0, width, BUF+1, 3) == 0
            previous = 0
            for i in range(3):
                rec = self.cpu.mem_read(BUF+1+i*(8+width), 8+width)
                assert int.from_bytes(rec[8:], "little") == 11*(i+1)
                stamp = int.from_bytes(rec[:8], "little")
                assert stamp > previous
                previous = stamp
            # The last address bit has EXIT1 asserted in the packed trace.
            assert len(self.trace) == len(rx)*46 + sum(gaps)
            assert sum([v & 1 for v, _ in self.trace[i+3:i+44]] == bits((0x39 << 34) | (0x80000000 << 2) | 2, 41)
                       for i in (j*46 + sum(gaps[:j]) for j in range(len(rx)))) == 3
        print("PASS  fixed-address 8/16/32-bit samples, exactly three triggers, completion timestamps and final data")

    def periodic_test(self):
        self.bind_dtm()
        dtm, rd = self.sym["g_dtm"], self.sym["g_rd_debug"]
        self.put(rd, self.word(dtm))
        self.put(rd+20, 8)  # MEMORY_SBA
        self.cpu.mem_write(rd+24, bytes([1, 2, 1, 4, 8, 32, 7, 0]))
        reg, records, n, due, late = BUF, BUF+128, BUF+64, BUF+72, BUF+80
        base, other = 0x80000000, 0x40000004
        access, initial, increment = 2 << 17, (2 << 17) | (1 << 20), (2 << 17) | 0x18000
        read = lambda addr: (addr << 34) | 1
        write = lambda addr, value: (addr << 34) | (value << 2) | 2
        address = lambda a: write(0x39, a)
        sbcs, sbdata = read(0x38), read(0x3c)
        # Both modes include configuration, pipelined data, final SBCS
        # verification and checked shutdown of autonomous bus accesses.
        self.ticks = 0xfffff800
        for contiguous, short, early, period in ((False, False, False, 250000), (True, True, False, 1),
                                                  (False, False, True, 1), (True, False, False, 1),
                                                  (True, False, True, 1)):
            size = 8 if contiguous and not short else 2
            stride = 8 + 4*size
            self.cpu.mem_write(reg, struct.pack("<QIIQII", base, 4*size if contiguous else 4, 4, other, 4, 4))
            self.cpu.mem_write(records, b"!"*(2*stride))
            self.put(n, 2)
            self.put(late, 0)
            first_due = self.ticks + 100000 if period > 1 else self.ticks - 1
            self.cpu.mem_write(due, struct.pack("<Q", first_due))
            # A true predicate yields between samples, never inside a set.
            predicate = (self.sym["probex_board_debug_gpio_available"] if early else
                         self.sym["probex_usb_protocol_reset_pending"]) | 1
            tx = [sbcs, 0, write(0x38, initial | 0x407000), 0, sbcs, 0]
            rx = [0, access, 0, 0, 0, initial]
            if size == 8:
                tx += [write(0x38, increment), sbcs, 0, address(base)] + [sbdata]*8 + [address(base)]
                rx += [0, 0, increment, 0] + [0, 0] + list(range(1, 8))
                if early:
                    rx += [0]
                else:
                    tx += [sbdata]*8
                    rx += [0] + list(range(8, 16))
                tx += [write(0x38, access), sbcs, 0, sbdata]
                rx += [0, access, 0]
                last, state = (8 if early else 16), access
            else:
                tx += [address(base), sbdata, address(base+4 if contiguous else other), sbdata] * (1 if early else 2)
                rx += [0, 0, 1, 0] + ([] if early else [2, 0, 3, 0])
                last, state = (2 if early else 4), initial
            tx += [sbcs, 0, write(0x38, access | 0x407000), sbcs, 0]
            rx += [last, state, 0, 0, access]
            assert len(tx) == len(rx)
            gaps = [self.idle]*len(rx)
            gaps[-4] = gaps[-1] = 0  # NOP drain of each pipeline
            self.dr_script(41, gaps, [v << 2 for v in rx])
            assert self.call("riscv_debug_sample_regions_sba", reg, 1 if contiguous else 2, 4,
                             records, stride, n, period, 0, due, late, predicate, 0) == 0
            self.check_dr(41, gaps, tx)
            assert self.word(n) == (1 if early else 2)
            assert self.word(late) == (period == 1)
            for i in range(self.word(n)):
                rec = self.cpu.mem_read(records+i*stride, stride)
                stamp = int.from_bytes(rec[:8], "little")
                assert stamp >= first_due + period*i
                assert struct.unpack(f"<{size}I", rec[8:]) == tuple(range(i*size+1, (i+1)*size+1))
            if early: assert self.cpu.mem_read(records+stride, stride) == b"!"*stride
            assert int.from_bytes(self.cpu.mem_read(due, 8), "little") == stamp + period
        stream = BUF + 320
        assert self.call("debug_transport_dmi_stream_bind", stream) == 0
        for width in (1, 2, 4):
            self.cpu.mem_write(reg, struct.pack("<IIII", base, 3, other, 2))
            for stop in (0, 1, 4, 7, 8, 9, 10):
                self.cpu.mem_write(records, b"!"*28)
                rx = [0 if i%2 else (i//2) << 2 for i in range(stop)] + [3]
                self.dr_script(41, 0, rx)
                got = self.call("probex_wire_jtag_periodic_batch", stream, reg, 2, 5, width, records, 28, 1, 0, 0, late)
                assert got == (stop//2 | ((stop%2) << 17) | (3 << 18) if stop < 10 else 5)
                assert len(self.trace) == 46*min(stop+1, 10)
                data = b"".join(i.to_bytes(width, "little") for i in range(1, stop//2))
                assert self.cpu.mem_read(records+8, 20) == data.ljust(20, b"!")
        print("PASS  CPU1 paced SBA across timer wrap, deadline/late, yield, 8/16/32-bit regions, autoincrement drain and fault positions")
        print(f"COUNT paced 8 words x2 at idle={self.idle}: 36 DMI frames including setup and drain, 43 with individual addresses")

    def wire_test(self):
        s = self.sym
        for name in ("shift", "scan_dr", "swd_wire_phase", "swd_packet", "swd_drw", "swd_read_window",
                     "probex_swd_transaction", "probex_wire_arm_jtag_mem_batch", "probex_board_jtag_sequence",
                     "probex_wire_jtag_sba_burst", "scan_dmi_status", "scan_dmi_data"):
            if self.gpio_fast and name == "swd_drw":
                assert s["__fast_begin"] <= s[name] < s["__fast_end"]
            else:
                assert s["__data_start__"] <= s[name] < s["__data_end__"]
        for hz in {0, 199999, 200000, 3000000, 5000000, 7000000, 25000001, 30000000, 50000000}.difference(self.rates):
            assert not self.call("probex_swd_start", hz)
        if not self.fast:
            for hz in (2000000, 4000000):
                assert not self.call("probex_swd_start", hz)
                assert not self.call("probex_board_debug_pins_acquire", hz)
        self.stuck_low = 1 << 28
        assert not self.call("probex_board_debug_pins_acquire", 1000000)
        assert not self.dir & 7 and not self.latch & (1 << 28)
        self.stuck_low = 0
        for hz in self.rates:
            assert self.call("probex_swd_start", hz)
            self.trace = []
            self.falling = []
            word = 0x81234567
            response = [0, 1, 0, 0] + bits(word, 32) + [word.bit_count() & 1, 0]
            self.samples = [0] * 8 + [v << 2 for v in response]
            assert self.call("probex_swd_exchange", 2, BUF, BUF + 4, 0)
            assert self.word(BUF) == word and self.cpu.mem_read(BUF + 4, 1) == b"\1"
            assert [x >> 1 for x, _ in self.trace[:8]] == bits(0xa5, 8)
            assert [d for _, d in self.trace] == [True]*8 + [False]*38 + [True]*8
            assert self.falling == [True]*7 + [False]*38 + [True]*9
            assert not self.latch & 1
            self.trace = []
            self.samples[44] ^= 4
            assert not self.call("probex_swd_exchange", 2, BUF, BUF + 4, 0)
            # WAIT before a successful write. No write data may be sent on WAIT.
            self.trace = []
            self.samples = [0]*8 + [0, 0, 4, 0, 0] + [0]*16 + [0, 4, 0, 0, 0]
            assert self.call("probex_swd_exchange", 0xd, BUF, BUF + 4, 0)
            assert [x >> 1 for x, _ in self.trace[34:]] == bits(word, 32) + [word.bit_count() & 1] + [0]*8
            # FAULT terminates immediately, persistent WAIT stops after eight attempts.
            for ack, attempts in ((4, 1), (2, 8)):
                self.trace = []
                self.samples = ([0]*9 + [v << 2 for v in bits(ack, 3)] + [0]*9) * attempts
                assert self.call("probex_swd_exchange", 2, BUF, BUF + 4, 0)
                assert self.cpu.mem_read(BUF + 4, 1) == bytes([ack])
                assert len(self.trace) == 21 * attempts and self.word(BUF) == word
        self.trace = []
        assert self.call("probex_board_debug_pins_acquire", 1000000)
        tx = [3, 0, 2, 1, 1, 3, 0, 2, 3, 2, 0]
        self.put(BUF, sum(v << (2*i) for i, v in enumerate(tx)))
        self.samples = [b << 3 for b in bits(0x5ba, len(tx))]
        assert self.call("probex_board_jtag_execute", BUF, BUF + 16, len(tx), 50, 1000000)
        assert self.cpu.mem_read(BUF + 16, 2) == b"\xba\x05" and [x for x, _ in self.trace] == tx
        self.trace = []
        req, rx = 0x1a55aa51346, 0x123456789ab
        self.cpu.mem_write(BUF, req.to_bytes(6, "little"))
        self.samples = [0]*3 + [b << 3 for b in bits(rx, 41)]
        assert self.call("probex_board_jtag_scan_dr_41_idle", BUF, BUF+16, 5, 50, 1000000)
        assert self.cpu.mem_read(BUF+16, 6) == rx.to_bytes(6, "little")
        assert [x for x, _ in self.trace] == [2, 0, 0] + bits(req, 40) + [3, 2, 0] + [0]*5
        self.trace = []
        assert self.call("scan_dmi_status", req & 0xffffffff, req >> 32, 1) == 4 | (rx & 3)
        assert len(self.trace) == 47
        assert self.call("probex_wire_arm_jtag_start", 500000)
        for bypass in (0, 1):
            self.trace = []
            assert self.call("probex_arm_jtag_scan", 7, 0, bypass, 1, BUF)
            assert len(self.trace) == 40 + bypass
            assert int.from_bytes(self.cpu.mem_read(BUF, 8), "little") == rx & ((1 << 35) - 1)
        print("PASS  two M33 contexts, CPBOOT, private vectors/stacks, shared SRAM, CTIMER0, dual heartbeat")
        print("PASS  reset vector, SRAM copy, BSS clear, U4 guard, SWD parity/WAIT/FAULT/turnaround, raw JTAG, DMI, JTAG-DP")
        assert self.call("probex_board_target_reset", 1, BUF)
        self.call("cpu0_poll")
        count = len(self.kicks)
        fault = self.word(self.sym["pa6_cpu1_vectors"] + 12)
        self.worker.emu_start(fault, EXIT, count=1000)
        assert self.word(self.sym["fault"] + 4) == 0x43505531
        assert not self.dir & (7 | 1 << 19) and not self.latch & (1 << 13 | 1 << 28)
        for _ in range(5):
            self.call("cpu0_poll")
        assert len(self.kicks) == count
        print("PASS  CPU1 fault handler parks GPIO and nRESET, CPU0 stops watchdog feeds")

    def poll(self):
        for _ in range(3):
            self.call("cpu0_poll")
            self.call("cpu1_poll")

    def interrupt(self, pending, status=0):
        self.put(USB, (self.word(USB) & (0x100ff | FORCE_FS)) | (self.speed << 22) | status)
        self.put(USB + 0x20, pending)
        self.call("USB1_IRQHandler")
        self.deliver_mailbox()

    def deliver_mailbox(self):
        if self.word(MAILBOX):
            saved = self.worker.context_save()
            self.call("cpu1_mailbox", stack=self.worker.reg_read(UC_ARM_REG_SP))
            self.worker.context_restore(saved)
            assert not self.word(MAILBOX)

    def transfer(self, i, data=b""):
        address = self.sym["list"] + 8*i
        desc = self.word(address)
        assert desc & ACTIVE and not desc & STALL, (i, hex(desc))
        size = (desc >> 11) & 0x7fff
        buf = DPRAM + (desc & 0x7ff)*64
        if i == 3 and "tx_bulk" in self.sym and buf - self.sym["tx_bulk"] in (0, 4160):
            assert self.speed == 2 and 512 < size <= 4160
        elif i == 3 and buf == self.sym.get("gpio_in"):
            assert self.speed == 2 and 512 < size <= 8192 and buf + size <= DPRAM + 0x4000
        elif i == 4 and buf == self.sym.get("rx_alt"):
            assert self.speed == 2 and size == 512
        else:
            assert buf == self.sym["packet"] + 512*i and size <= 512
        if i & 1:
            data = bytes(self.cpu.mem_read(buf, size))
        else:
            assert len(data) <= size
            # USB.5 can overwrite the rest of the last 8-byte unit on HS OUT.
            padding = -len(data) % 8 if self.speed == 2 else 0
            self.cpu.mem_write(buf, data + b"\xa5" * padding)
        self.put(address, (desc & ~ACTIVE) - (len(data) << 11))
        self.interrupt(1 << i)
        return data

    def setup(self, kind, op, value, index=0, length=0):
        request = struct.pack("<BBHHH", kind, op, value, index, length)
        self.cpu.mem_write(self.sym["setup"], request)
        self.interrupt(1, 1 << 8)

    def usb_halt_test(self):
        out = self.sym["list"] + 4*8
        for delay in (4, -2):  # ACTIVE late, then EPSKIP pending after ACTIVE cleared
            self.skip_delay = delay
            assert self.word(out) & ACTIVE
            self.setup(2, 3, 0, 2)
            assert self.word(out) == STALL and not self.word(USB + 0x14)
            assert self.transfer(1) == b""
            self.setup(0x82, 0, 0, 2, 2)
            assert self.control_in() == b"\1\0"
            self.setup(2, 1, 0, 2)
            assert self.transfer(1) == b""
            assert self.word(out) & ACTIVE and self.word(out) & (1 << 28)
        self.skip_delay = -1  # skip acknowledged, hardware still owns the descriptor
        original = self.word(out)
        self.setup(2, 3, 0, 2)
        assert self.word(self.sym["list"]) & STALL and self.word(out) == original
        self.skip_delay = 0
        self.setup(2, 3, 0, 0x8f)  # endpoint does not exist
        assert self.word(self.sym["list"]) & STALL and self.word(out) == original
        self.setup(0x82, 0, 0, 2, 2)
        assert self.control_in() == b"\0\0"
        print("PASS  IP3511 ACTIVE/EPSKIP ordering, timeout, EP0 stall recovery and DATA0 re-arm")

    def descriptor(self, value):
        self.setup(0x80, 6, value, 0, 255)
        return self.control_in()

    def control_in(self):
        result = self.transfer(1)
        while self.word(self.sym["list"] + 8) & ACTIVE:
            result += self.transfer(1)
        self.transfer(0)
        return result

    def control(self, op, body=b"", tunnel=0, status=0):
        request = struct.pack("<BBHHBB", tunnel, 0, 1, len(body), op, 0) + body
        mps = 512 if self.speed == 2 else 64
        for i in range(0, len(request), mps):
            self.transfer(4, request[i:i+mps])
            self.poll()
        reply = self.transfer(3)
        while self.word(self.sym["list"] + 24) & ACTIVE:
            reply += self.transfer(3)
        flags = 5 if status else 1
        assert reply[:8] == struct.pack("<BBHHBB", tunnel, flags, 1, len(reply)-8, op, status), reply[:32].hex()
        return reply[8:]

    def tunnel_test(self):
        assert self.control(0x27, b"\0") == struct.pack("<BBBBHHH", 2, 0, 5, 0, 32, 1200, 5000)
        caps = self.control(0x0a, tunnel=3)
        swd, jtag = struct.unpack_from("<HH", caps, 4)
        assert swd & 0x4000 and jtag & 0xc000 == 0xc000
        # Arm PROBE_SWD includes 130 SWJ select cycles ahead of the read header.
        dpidr = 0x2ba01477
        self.trace = []
        self.samples = [0]*138 + [0, 4, 0, 0] + [v << 2 for v in bits(dpidr, 32)] + [dpidr.bit_count() % 2 << 2]
        assert self.control(1, struct.pack("<I", 100000), tunnel=3) == struct.pack("<II", 1, dpidr)
        assert len(self.trace) == 184
        # Two queued requests share SELECT/CSW. The second operation
        # finishes before the USB host collects the first IN transfer.
        for write in (False, True):
            op = 4 if write else 3
            frames, replies = b"", []
            packets = [(8, 0), (3, 0), (14, 0x52)]
            for tag in (1, 2):
                address, value = 0x20000000 + 4*tag, 0x81234560 + tag
                body = struct.pack("<IIHBB", 1000000, address, 1, 0, 0)
                payload = struct.pack("<I", value)
                if write:
                    body += payload
                    payload = b""
                frames += struct.pack("<BBHHBB", 3, 0, tag, len(body), op, 0) + body
                replies.append(struct.pack("<BBHHBB", 3, 1, tag, len(payload), op, 0) + payload)
                packets += [(5, address), (13, value) if write else (15, 0),
                            (14, 0 if write else value), (6, 0)]
            expected = self.swd_script(packets)
            self.transfer(4, frames)
            self.call("cpu0_poll")
            self.call("cpu1_poll")
            self.check_swd(expected + [0] * 8)
            for reply in replies:
                assert self.transfer(3) == reply
                self.poll()
        print("PASS  paired USB MEM_READ and MEM_WRITE, one SELECT/CSW setup per pair, ordered replies")
        self.control(0x23)
        hz = self.burst_hz if self.burst else 1000000
        assert self.control(0x21, struct.pack("<II", 1, hz))[0] == 1
        info = self.control(1, tunnel=2)
        assert info[4] & 8 and struct.unpack_from("<4I", info, 24) == (0x17, 0, 0, 0x8a0)
        # Mixed constant-TMS runs, omitted capture, 13-bit tail and 64-bit record.
        self.trace = []
        self.samples = [8] * (5 + 13 + 64)
        sequence = bytes([3, 0x45, 0x15, 0x8d, 0x47, 0x12, 0xc0]) + bytes(range(8))
        assert self.control(7, sequence, tunnel=2) == b"\xff\x1f" + b"\xff"*8
        expected = [2 | b for b in bits(0x15, 5)] + bits(0x1247, 13)
        expected += [2 | b for byte in range(8) for b in bits(byte, 8)]
        assert [v for v, _ in self.trace] == expected
        # Non-byte-aligned scan, spanning multiple USB packets in both directions.
        count = 4101
        self.trace = []
        self.samples = [8 if i % 8 in (0, 3, 6) else 0 for i in range(count)]
        body = struct.pack("<BH", 0, count) + b"\xe4" * ((count + 3)//4)
        result = self.control(2, body, tunnel=2)
        assert result == struct.pack("<H", count) + b"\x49" * 512 + b"\x09"
        assert [v for v, _ in self.trace] == [i % 4 for i in range(count)]
        self.control(0x23)
        assert not self.dir & 7

    def cdc_marker(self, channel, second=False):
        status = 0x40082060 if second else 0x40082058
        if hasattr(self, "flags") and isinstance(self.flags, dict):
            self.flags[status] |= 1 << channel
        else:
            for addr in (0x40082040, 0x40082058, 0x40082060):
                self.put(addr, (1 << channel) if addr == status else 0)
        self.call("DMA0_IRQHandler")
        if not hasattr(self, "flags"):
            self.put(status, 0)

    def cdc_tx_data(self):
        desc = self.word(0x40082008) + 5*16
        assert self.word(desc+8) == UART+0xe20
        count = 1 + ((self.word(desc) >> 16) & 1023)
        return bytes(self.cpu.mem_read(self.word(desc+4)+1-count, count))

    def cdc_rx_byte(self, pos, value):
        desc = self.word(0x40082008) + 4*16
        for _ in range((pos // 512) % 4):
            desc = self.word(desc+12)
        assert self.word(desc+4) == UART+0xe30
        self.cpu.mem_write(self.word(desc+8)-511+pos%512, bytes([value]))
        remaining = (510-pos%512) & 1023
        self.put(0x40082448, (self.word(desc) & ~(1023 << 16)) | remaining << 16)
        if pos % 512 == 511:
            self.cdc_marker(4, bool(pos & 512))

    def concurrent_scan(self, hello):
        # Keep the body in one OUT packet so the engine borrows it in place.
        assert self.control(0x21, struct.pack("<II", 1, 1000000))[0] == 1
        body = struct.pack("<BH", 0, 128) + b"\xe4" * 32
        scan = struct.pack("<BBHHBB", 2, 0, 7, len(body), 2, 0) + body
        self.trace, self.samples = [], [8] * 128
        self.transfer(4, scan)
        self.call("cpu0_poll")

        def pump_uart():
            self.transfer(8, b"concurrent")
            self.call("cpu0_poll")
            assert self.cdc_tx_data() == b"concurrent" and self.dir & 1
            self.cdc_marker(5)
            assert len(self.trace) == 17

        self.call("cpu1_poll", interrupt_at=17, during_scan=pump_uart)
        self.poll()
        assert [x for x, _ in self.trace] == [i % 4 for i in range(128)]
        assert self.transfer(3) == struct.pack("<BBHHBBH", 2, 1, 7, 18, 2, 0, 128) + b"\xff" * 16
        assert struct.unpack_from("<II", self.control(0x0c)) == (17, 1)
        assert struct.unpack_from("<I", self.control(0x08), 28)[0] >= 1

        # Reset and reconfigure before returning the borrowed buffer. CPU0
        # cannot arm new OUTs, send the old reply or overwrite this span.
        self.trace = []
        self.transfer(4, scan)
        self.call("cpu0_poll")
        assert self.call("pa6_rx_peek", BUF) == len(scan)
        borrowed = self.word(BUF)
        assert self.cpu.mem_read(borrowed, len(scan)) == scan

        def reconfigure():
            self.transfer(4, scan)  # queued behind the active request
            self.interrupt(1 << 31, 1 << 26)
            assert not self.dir & (7 | 1 << 19)
            self.setup(0, 9, 1)
            self.transfer(1)
            for _ in range(4):
                self.call("cpu0_poll")
            assert self.cpu.mem_read(borrowed, len(scan)) == scan
            assert not self.call("probex_usb_is_configured")
            assert not self.word(self.sym["list"] + 32) & ACTIVE

        self.call("cpu1_poll", interrupt_at=23, during_scan=reconfigure)
        self.poll()
        assert len(self.trace) == 23 and self.call("probex_usb_is_configured")
        assert not self.word(self.sym["list"] + 24) & ACTIVE
        assert self.control(1, hello)[:2] == b"\2\0"
        assert self.control(0x21, struct.pack("<II", 1, 100000))[0] == 1
        self.control(0x23)
        print("PASS  CPU0 UART during CPU1 scan, diagnostics, borrowed RX across reset, stale reply dropped, reconnect")

    def tx_test(self, hello):
        # Two frames in one receive span. CPU1 may fill the second slot
        # while CPU0 is waiting for the host to collect the first reply.
        def request(tag):
            return struct.pack("<BBHHBB", 0, 0, tag, 0, 0x0b, 0)

        self.transfer(4, request(71) + request(72))
        self.poll()
        for tag in (71, 72):
            reply = self.transfer(3)
            assert reply[:8] == struct.pack("<BBHHBB", 0, 1, tag, len(reply)-8, 0x0b, 0)
            self.poll()

        # Host stalls longer than the vendor IN deadline. CPU1 receives the
        # abandonment event, but only CPU0 can retire the late USB transfer.
        self.transfer(4, request(73))
        self.poll()
        self.ticks += self.hz * 21 // 10
        self.poll()
        assert self.transfer(3)[2:4] == struct.pack("<H", 73)
        assert self.control(1, hello)[:2] == b"\2\0"
        assert struct.unpack_from("<I", self.control(0x08), 16)[0] == 1
        print("PASS  partial RX, two overlapping replies, IN timeout, late completion and new HELLO")

        self.transfer(4, request(74))
        self.poll()
        assert self.word(self.sym["list"] + 24) & ACTIVE
        assert self.call("probex_board_debug_pins_acquire", 100000)
        assert self.call("probex_board_target_reset", 1, BUF)
        self.setup(2, 1, 0, 0x81)
        # No CPU1 foreground poll before checking the IRQ release.
        assert not self.dir & (7 | 1 << 19) and not self.latch & (1 << 13 | 1 << 28)
        assert self.transfer(1) == b""
        self.poll()
        assert self.control(1, hello)[:2] == b"\2\0"
        print("PASS  CLEAR_FEATURE on busy vendor IN parks debug and nRESET in CPU1 IRQ")

    def usb_test(self, speed, disabled=False, apv2=False, cjtag=False):
        self.speed = speed
        mps = 512 if speed == 2 else 64
        assert self.word(PHY_RX) & ENVADJ == 2
        self.interrupt(1 << 31, 1 << 26)
        assert bool(self.word(USB) & FORCE_FS) == (speed == 1)
        assert self.word(USB + 8) == self.sym["list"]
        self.poll()
        assert self.descriptor(0x100)[8:12] == struct.pack("<HH", 0x34b7, 0x8003)
        assert not self.word(PHY_RX) & ENVADJ
        assert self.descriptor(0x302)[2:].decode("utf-16-le") == "ProbeX MCU-Link PA6"
        assert self.descriptor(0x303)[2:].decode("utf-16-le").startswith("PXML-")
        self.setup(0xc0, 0x17, 0, 7, 512)
        assert b"WINUSB" in self.control_in()
        self.setup(0, 5, 42)
        assert self.transfer(1) == b"" and self.word(USB) & 127 == 42
        config = self.descriptor(0x200)
        assert len(config) == config[2] and config[4] == 3
        assert config[22:24] == struct.pack("<H", mps)
        assert self.descriptor(0x700)[22:24] == struct.pack("<H", 64 if mps == 512 else 512)
        self.setup(0, 9, 2)
        assert self.word(self.sym["list"]) & STALL
        self.setup(0, 9, 1)
        self.transfer(1)
        self.poll()
        assert self.call("probex_usb_is_configured")
        if not (cjtag or apv2 or disabled):
            self.usb_halt_test()
        hello = struct.pack("<BBBH", 2, 2, 0, 8180)
        assert self.control(1, hello)[:5] == b"\2\0\0\xf4\x1f"
        assert self.control(0x0b)[:2] == bytes([1, 18])
        transports = self.control(0x20)
        if disabled:
            assert all(transports[i+5:i+28] == bytes(23) for i in range(0, 144, 24))
            assert self.control(0x2a) == b"\1" + bytes(11)
            assert self.control(10, b"\x02", 3)[:4] == bytes([2, 16, 0, 0])
            assert not self.call("cjtag_gpio_acquire", 100000)
            assert not self.call("probex_swd_start", 100000)
            assert not self.call("probex_board_debug_pins_acquire", 100000)
            assert not self.call("probex_board_target_reset", 1, BUF)
            self.setup(0x21, 0x22, 1, 1)
            self.transfer(1)
            assert not self.cpu.mem_read(self.sym["opened"], 1)[0]
            print("PASS  J4/J5 disable UART, debug, nRESET and transport reporting")
            return
        assert [transports[i+5] for i in range(0, 144, 24)] == [1, 1, 1, 1, 0, 0]
        for kind in (1, 3, 4):
            fast = self.fast
            expected = (4000000, 0x17) if fast else (1000000, 3)
            high = (30000000, 0x40000017, 0) if self.burst_hz == 30000000 else (50000000, 0x17, 1 << 18)
            cap = high if self.burst and fast else (*expected, 0)
            sub = 0x820
            if self.gpio_fast and self.burst and fast:
                cap, sub = (30000000, 0x4214977f, 0), 0x8a0
            assert struct.unpack_from("<5I", transports, 8 + (kind-1)*24) == (*cap, 0, sub)
        assert struct.unpack_from("<5I", transports, 32) == (4000000, 0x17, 0, 0, 0x8a0)
        assert self.control(0x2a)[1:3] == bytes([12, 3])
        assert list(self.control(2)[1::3]) == [0, 1, 2, 3, 5]
        if cjtag:
            for kind in (5, 6):
                pos = 4 + 24*(kind-1)
                assert transports[pos:pos+24] == bytes([kind]) + bytes(23)
                self.control(0x21, struct.pack("<II", kind, 100000), status=13)
            self.control(1, tunnel=4, status=13)
            from pa6_cjtag import check_cjtag
            check_cjtag(self)
            return
        if apv2:
            from pa6_apv2 import check_apv2
            if self.gpio_fast and self.burst:
                check_gpio_regions(self)
            check_apv2(self)
            return
        self.tunnel_test()
        self.stuck_low = 1 << 13
        assert not self.call("probex_board_target_reset", 1, BUF)
        assert not self.dir & (1 << 19) and not self.latch & (1 << 13)
        self.stuck_low = 0
        self.setup(0xA1, 0x21, 0, 1, 7)
        assert self.control_in() == struct.pack("<IBBB", 115200, 0, 0, 8)
        coding = struct.pack("<IBBB", 921600, 2, 2, 7)
        for requested in (coding, bytes(7)):
            self.setup(0x21, 0x20, 0, 1, 7)
            self.transfer(0, requested)
            self.transfer(1)
            self.setup(0xA1, 0x21, 0, 1, 7)
            assert self.control_in() == coding
        self.setup(0x21, 0x22, 1, 1)
        self.transfer(1)
        assert self.cpu.mem_read(self.sym["opened"], 1)[0]
        self.transfer(8, b"ABC")
        self.call("cpu0_poll")
        assert self.cdc_tx_data() == b"ABC"
        self.transfer(8, b"next")
        self.call("cpu0_poll")
        assert self.cdc_tx_data() == b"ABC"
        self.cdc_marker(5)
        assert self.cdc_tx_data() == b"next"
        self.cdc_marker(5)
        self.cdc_rx_byte(0, ord("D"))
        self.ticks += 100000
        for _ in range(16):
            self.call("cdc_uart_bridge_poll", 0)
        assert self.transfer(7) == b"D"
        # A full CDC batch must be sent as one or eight packets, plus exactly one ZLP.
        data = bytes(range(256))*2
        self.cpu.mem_write(BUF, data)
        assert self.call("probex_usb_cdc_submit", BUF, len(data))
        assert b"".join(self.transfer(7) for _ in range(512//mps)) == data
        assert self.transfer(7) == b""
        self.concurrent_scan(hello)
        self.tx_test(hello)
        for reset in (False, True):
            assert self.call("probex_board_debug_pins_acquire", 100000)
            assert self.call("probex_board_target_reset", 1, BUF)
            assert self.dir & (1 << 19) and self.latch & (1 << 13)
            if reset:
                self.interrupt(1 << 31, 1 << 26)
            self.setup(0, 9, 1)
            self.transfer(1)
            self.poll()
            assert not self.dir & (7 | 1 << 19) and not self.latch & (1 << 13 | 1 << 28)
            assert not self.cpu.mem_read(self.sym["opened"], 1)[0]
            assert self.control(1, hello)[:2] == b"\2\0"
        # Preempt an SRAM scan with a USB reset while TCK is high. Preserve the
        # suspended CPU's registers and stack, but keep all IRQ memory writes.
        hz = self.burst_hz if self.burst else 1000000
        assert self.call("probex_board_debug_pins_acquire", hz)
        assert self.call("probex_board_target_reset", 1, BUF)
        self.trace = []
        assert not self.call("probex_board_jtag_execute", BUF, BUF+16, 32, (self.hz//2 + hz-1)//hz, hz, interrupt_at=5)
        assert len(self.trace) == 5 and self.word(GPIO + 0x2080) == 0xffffffff
        assert not self.dir & (7 | 1 << 19) and not self.latch & (1 | 1 << 13 | 1 << 28)
        self.interrupt(1 << 31, 1 << 24)  # detach
        assert not self.word(USB) & FORCE_FS and not self.word(PHY_RX) & ENVADJ
        self.interrupt(1 << 31, (1 << 24) | (1 << 28))  # attach
        assert self.word(PHY_RX) & ENVADJ == 2
        print(f"PASS  USB MPS {mps}, USB.4/.5 model, WinUSB, CDC/UART, ZLP, HELLO, SWD probe, "
              "direct JTAG sequences, 4101-bit JTAG, reset interlock, mid-scan USB reset and detach")


def check_gpio_regions(p):
    """TAR wrap, adjacency, repeated addresses and delayed responses over USB."""
    from pa6_apv2 import Wire, attach, APACC, DPACC
    hz = 20000000
    a = 0x200003fc
    # Adjacent descriptors at 0x400/0x404 may merge, the first and last
    # require separate TAR writes. Every DRW value is deliberately unique.
    body = struct.pack("<IBIHHI", hz, 0, a, 4, 2, 0)
    body += b"".join(struct.pack("<IH", addr, 4) for addr in (a+4, a+8, a))
    expected = [0x3ffc1234, 0xff35dcba, 0x80000000, 0xdeadbeef]

    def check(reply):
        assert reply[:8] == struct.pack("<IHH", 150000000, 16, 2)
        assert len(reply) == 56
        for i in range(2):
            assert struct.unpack_from("<4I", reply, 16+24*i) == tuple(v ^ i for v in expected)

    w = Wire(p)
    for req, v in [(8, 0), (3, 0), (14, 0x52)]:
        w.swd(req, v, 1)
    for i in range(2):
        v0, v1, v2, v3 = [v ^ i for v in expected]
        for req, v in [(5, a), (15, 0), (14, v0), (5, a+4), (15, 0), (15, v1),
                       (14, v2), (5, a), (15, 0), (14, v3), (6, 0)]:
            w.swd(req, v, 1)
    check(w.send(7, body))
    w = Wire(p)
    req = struct.pack("<IBBH", hz, 3, 0, 2)
    for op, v in [(8, 0xf0), (6, 0), (15, 0), (14, 0x84770001), (6, 0), (7, 0), (14, 2), (6, 0)]:
        w.swd(op, v, 1)
    req += b"".join(struct.pack("<BBBBBBI", 6, 8, 3, 0, offset, 0, 0) for offset in [252, 244])
    assert w.send(11, req) == struct.pack("<HHIIQIQ", 2, 65535, 0, 1, 0x84770001, 1, 2)
    # A successful write must not be issued again if the next read
    # stalls. CSW restoration is permitted only after a confirmed abort.
    for failure in ("ok", "wait", "fault", "sticky", "status_wait"):
        w = Wire(p)
        req = struct.pack("<IBBH", hz, 3, 0, 2)
        req += struct.pack("<BBBBBBII", 5, 12, 0, 32, 0, 0, a, 0x98765432)
        req += struct.pack("<BBBBBBII", 5, 12, 0, 32, 1, 0, a, 0)
        for op, v in [(8, 0), (6, 0), (3, 0), (14, 0x52), (6, 0), (1, 0x42),
                      (3, 0), (14, 0x42), (6, 0), (5, a), (13, 0x98765432), (14, 0), (6, 0)]:
            w.swd(op, v, 1)
        if failure == "wait":
            for _ in range(8):
                w.swd(15, 0, ack=2)
            w.swd(0, 0x1f)
        elif failure == "fault":
            w.swd(15, 0, ack=4)
        else:
            w.swd(15, 0, 1)
            w.swd(14, 0x12345678, 1)
            if failure == "status_wait":
                for _ in range(8):
                    w.swd(6, 0, ack=2)
            else:
                w.swd(6, 0x20 if failure == "sticky" else 0, 1)
        if failure in ("ok", "wait"):
            for op, v in [(1, 0x52), (14, 0), (6, 0)]:
                w.swd(op, v, 1)
        if failure == "ok":
            assert w.send(11, req) == struct.pack("<HHIIQIQ", 2, 65535, 0, 0, 0, 0, 0x12345678)
        else:
            assert w.send(11, req, 4 if failure.endswith("wait") else 8) == struct.pack("<HHIIQ", 1, 1, 0, 0, 0)
    print("PASS  SWD DFP mixed read/write, TAR reuse, WAIT cleanup, fault index and sticky status")
    attach(p, 0, hz, False)
    w = Wire(p, True)
    for ir, op, data, result in [(DPACC, 4, 0, 0), (APACC, 1, 0, 0x52),
                                  (APACC, 0, 0x52, 0), (DPACC, 3, 0, 0)]:
        w.instruction(ir)
        w.dr(op, data, ack=2)
        w.instruction(DPACC)
        w.dr(7, result=result, ack=2)
    for i in range(2):
        v0, v1, v2, v3 = [v ^ i for v in expected]
        w.instruction(APACC)
        for op, data, previous in [(2, a, 0), (7, 0, 0), (2, a+4, v0), (7, 0, 0),
                                   (7, 0, v1), (2, a, v2), (7, 0, 0)]:
            w.dr(op, data, previous, 2)
        w.instruction(DPACC)
        w.dr(7, result=v3, ack=2)
        w.dr(3, ack=2)
        w.dr(7, ack=2)
    check(w.send(7, body))
    assert p.control(0x23) == b""
    print("PASS  SWD/JTAG region plan and AP bank reuse, USB to pin traces and replies")


if __name__ == "__main__":
    build = Path(sys.argv[1])
    check_core_boundary(build)
    assert Probe(build, usb_pll=True).pll_polls == 5
    assert Probe(build, usb_pll=False).pll_polls >= 50
    print("PASS  SDK USB1 16 MHz clock, PHY power, delayed PLL lock before soft-connect")
    Probe(build, stall_boot=True)
    Probe(build, stall_timer=True)
    Probe(build, stall_irq=True)
    probe = Probe(build)
    probe.wire_test()
    if probe.gpio_fast:
        fast = Probe(build, revision=1)
        fast.wire_test()
        fast = Probe(build, revision=1)
        Probe(build, revision=1).rv_phase_test()
        Probe(build, revision=1).rv_batch_test()
        Probe(build, revision=1).stream_test(30000000)
        Probe(build, revision=1).progbuf_test(30000000)
        Probe(build, revision=1).gpio30_test()
        Probe(build, revision=1).gpio_monitor_test()
        Probe(build, revision=1).gpio_jtag_monitor_test()
        fast.field_boundaries(30000000)
        Probe(build, revision=1).chained_drw_test()
        fast.swd_batch_test()
        Probe(build, revision=1).jtag_batch_test()
        Probe(build, revision=1).usb_test(2)
        Probe(build, revision=1).usb_test(2, apv2=True)
    for directory in sys.argv[2:]:
        reference = Probe(Path(directory), reference=True)
        reference.count_io(baseline=True)
    Probe(build).count_io()
    Probe(build).field_boundaries()
    Probe(build).chained_drw_test()
    Probe(build).swd_batch_test()
    Probe(build).jtag_batch_test()
    Probe(build).checked_burst_test()
    Probe(build).progbuf_test()
    Probe(build).dmi_job_test()
    Probe(build).dmi_busy_test()
    Probe(build).register_test()
    Probe(build).stream_test()
    Probe(build).fixed_sample_test()
    Probe(build).periodic_test()
    for speed in (2, 1):
        Probe(build).usb_test(speed)
        Probe(build).usb_test(speed, apv2=True)
        Probe(build).usb_test(speed, cjtag=True)
    Probe(build, debug=False, vcom=False).usb_test(2, disabled=True)
