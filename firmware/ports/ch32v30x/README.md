# CH32V30x ProbeX Port Guide (CH32V317 & WCH-LinkE)

[简体中文](README.zh-CN.md)

This port (`PROBEX_PORT=ch32v30x`) brings the ProbeX V2.0 firmware core to two WCH CH32V30x boards: **CH32V317** (default `PROBEX_BOARD=ch32v317`, `profile` ID `19`, with a self-hosted 8 KiB LZ4 HC SRAM USB IAP bootloader) and **WCH-LinkE** (`PROBEX_BOARD=wchlinke`, CH32V305FBP6, `profile` ID `20`, preserving the factory 8 KiB IAP bootloader — see [WCH-LinkE (CH32V305)](#wch-linke-ch32v305)). Both boards expose WCH two-wire **RVSWD** (100 / 500 kHz and 1 / 2 / 3 / 4 / 6 / 8 / 10 MHz) and a DMA-backed **CDC ACM** UART bridge over USB 2.0 (`2,040 B` max ProbeX wire payload; CH32V317 negotiates 512 B HS when HSE is present or 64 B FS without HSE, while WCH-LinkE runs 64 B FS on HSI). Arm, 4-wire JTAG, cJTAG, `nRESET`, VTref sensing, and status LEDs are disabled.

The 8 KiB LZ4 HC SRAM bootloader was verified on commit `671669e` (earlier split-Flash bench measurements on `6549c37`) with repository version `0.7.1` and WCH GCC 15.2. Commit `18e20dd` splits the bootloader and application into standalone CMake projects, switches external dependencies to `openwch/ch32v307` (`8b3699d9`) and mainline `cherry-embedded/CherryUSB` `v1.6.1` (`c9625ffa`, last mainline release carrying `port/ch32/ch32hs/usb_dc_usbhs.c`), and patches a generated copy of `usb_dc_usbhs.c` in `sdk.cmake` to defer clearing `INT_FG` until the end of each IRQ branch.

## Build

Run the commands below from `firmware/`. Required host tools: CMake, Ninja, Python 3, `pyelftools`, `pyusb`, `libusb`, and `pyserial`. The default 8 KiB LZ4 HC bootloader also requires host `liblz4` (on macOS: `brew install lz4`; pass `-DCH32_HOST_LZ4=/path/to/liblz4.dylib` for non-standard locations).

```sh
export PATH="$HOME/DevTools/riscv32-wch-elf-gcc-15/bin:$PATH"
tc=$PWD/ports/ch32v30x/toolchain.cmake
# Bootloader + optional SRAM installer (standalone CMake project)
cmake -S ports/ch32v30x/iap -B build/ch32v317-iap -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$tc" -DPython3_EXECUTABLE="$(which python3)" \
  -DCH32V307_SDK_DIR=/path/to/openwch-ch32v307 \
  -DPROBEX_CHERRYUSB_DIR=/path/to/CherryUSB
cmake --build build/ch32v317-iap --target iap install_iap
# ProbeX application (standalone CMake project)
cmake -S . -B build/ch32v317 -G Ninja -DPROBEX_PORT=ch32v30x \
  -DCMAKE_TOOLCHAIN_FILE="$tc" -DPython3_EXECUTABLE="$(which python3)" \
  -DCH32V307_SDK_DIR=/path/to/openwch-ch32v307 \
  -DPROBEX_CHERRYUSB_DIR=/path/to/CherryUSB
cmake --build build/ch32v317 --target probex
sh tests/ch32_iap/run.sh
```

Optional bench-only CMake flags:

- `-DCH32_TEST_SDI=ON`: expose WCH SDI reference rates (100/500 kHz, 1/2/8 MHz) for bench testing only (off by default).
- `-DCH32_WIRE_TIMING=ON`: capture timed GPIO edges and fast payload cycle counts in SRAM.

CI (`.github/workflows/firmware.yml`, job `ch32v30x`) builds `ch32v317-iap`, `ch32v317`, and `wchlinke` with the pinned dependencies, runs `tests/ch32_iap/run.sh`, verifies both `probex.json` manifests, and packages `ProbeX-CH32V317.zip` (`probex.{bin,json,hex}`, `iap.{elf,hex}`, `install_iap.elf`, READMEs, licenses, and `SHA256SUMS`) and `ProbeX-WCH-LinkE.zip` (`probex.{bin,json,hex}`, READMEs, licenses, and `SHA256SUMS`).

## Wiring and USB Identities

**Fixed 3.3 V logic only.** Power all boards independently and share a common `GND`.

| Function | CH32V317 Pin | Connected To | Notes |
|---|---|---|---|
| Upstream debug / recovery | `PA13` (SWDIO), `PA14` (SWCLK) | Upstream WCH-LinkE RVSWD | Always kept enabled by BL and app |
| Probe boot log | `PA9` (USART1 TX) | Upstream WCH-LinkE RX | 115200 8N1 TX-only boot/debug logs (`PA10` RX is not initialized) |
| Target WCH RVSWD | `PC0` (SWIO), `PC2` (SWCLK) | Target `PA13` (SWDIO), `PA14` (SWCLK) | High-Z outside sessions, weak pull-up on receive; no `nRESET` |
| Target UART (CDC ACM) | `PA2` (USART2 TX), `PA3` (USART2 RX) | Target `PA10` (RX), `PA9` (TX) | 1200–4,000,000 bps, 8N1/8O1/8E1, 1/2 stop bits, DTR-gated |

Bench identities:

- **Upstream WCH-LinkE** RV 2.11: USB path `8.3.4`, `1a86:8010`, serial `86D78F060BB3`.
- **CH32V317** (chip ID `0x3173b568`, USB path `8.3.1`):
  - Application: `34b7:8003`, product `ProbeX CH32V317`, serial `PX317-DD7BC557`, `profile` `19`, CDC `/dev/cu.usbmodemPX317_DD7BC5572`.
  - IAP bootloader: `34b7:8317` (experimental PID — confirm assignment before production), product `ProbeX CH32V317 IAP`, serial `PX317-IAP-<limit>` (e.g. `PX317-IAP-134443008`). Always re-check the physical USB path after changing ports.
- **Downstream target CH32L103**: USB used for power only. Test firmware is built externally in `/Volumes/aigo_1t/DevPkgs/wch/demo/ch32l103-probex` (ELF: `build/l103.elf` in that directory); verify it is safe to overwrite the target before flashing. The former in-tree v1 project has been removed. The smoke test resolves `signature`, `version`, `counter`, and `scratch` dynamically from the ELF passed on the command line.

## Memory Layout and First Installation

At startup the application checks for an 8 MHz HSE. If ready, the USBHS controller negotiates HS with FS fallback. On timeout, both PLLs use the 8 MHz HSI and the application offers FS only. The application runs at 144 MHz. The IAP always uses the 8 MHz HSI for both PLLs, runs at 96 MHz, and offers FS only. DMA buffers are 4-byte aligned.

Per `CH32FV2x_V3xRM` `OBR[9:7]` (`RAM_CODE_MOD`), the tested board reports `OBR=0x03fffd7c`, mode `010` (**224 KiB CODE / 96 KiB SRAM**). The 288 KiB size reported by flashing tools is not treated as executable CODE. On layout mismatch, firmware halts without modifying option bytes.

The bootloader fits entirely in the first 8 KiB (`[0x08000000, 0x08002000)`), leaving the full 212 KiB (`[0x08002000, 0x08037000)`) for the application and the last 4 KiB page (`0x08037000`) for boot metadata.

In the 8 KiB build:

1. `iap_ram.elf` is linked in SRAM (`0x20000000`, 32 KiB) with `-Oz -flto -msave-restore` and `CONFIG_USBDEV_EP0_INDATA_NO_COPY` so USB EP0 serves aligned SRAM descriptors directly.
2. `scripts/ch32_lz4.py` compresses `iap_ram.bin` (`8,288 B`) into a single raw LZ4 HC (level 12) block (`generated/iap_lz4.inc`).
3. `iap.elf` links a stackless C entry (`ports/ch32v30x/iap/reset.c`) at alias `0x00000000` (physical `0x08000000`) that decompresses the payload directly to `0x20000000` (using already-written output for back-references, no separate dictionary), masks `USBHS_IRQn` with `fence.i`, and jumps to `0x20000000`.
4. `scripts/check_ch32_layout.py` runs post-build to verify `.reset` uses none of `sp`/`gp`/`tp`/`ra` and emits `fence.i`, verifies an LZ4 decompression roundtrip against `iap_ram.bin`, checks Flash/SRAM partition bounds, and generates `generated/iap_pages.inc` and `probex.json`.
5. Use `iap_ram.elf` symbols when debugging the IAP body. Application handoff still runs in machine mode inside `__wrap_SystemInit`.

| Region | Physical Base | Used / Budget (B) | Free (B) |
|---|---|---:|---:|
| BL unpacker + LZ4 HC payload | `0x08000000` | `264 + 7,126` / `8,192` | `802` |
| Application (incl. alignment & `.data` LMA) | `0x08002000` | `127,040` / `217,088` | `90,048` |
| Boot metadata page (exclusive 4 KiB page) | `0x08037000` | `20` / `4,096` | `4,076` |
| BL SRAM (startup/vectors, text/rodata, data, BSS, min stack) | `0x20000000` | `480 + 7,764 + 44 + 5,232 + 4,096` / `32,768` | `15,152` |
| App SRAM (data, BSS, min stack) | `0x20000000` | `140 + 43,396 + 12,288` / `98,304` | `42,480` |

Stack figures are linker-reserved minimums (worst-case interrupt nesting was not measured). The optional SRAM installer (`install_iap.elf`, single RWX SRAM segment) marks metadata as `IAP_UPDATING`, erases/programs/verifies the 8 KiB `iap.elf` pages in reverse order so the reset page is written last, and writes `0x317` to `install_status` on success. Use it only after confirming the upstream LinkE is connected to V317.

```sh
D=$PWD/build/ch32v317-iap
addr=$(riscv32-wch-elf-nm "$D/install_iap.elf" | awk '$3=="install_status"{print $1}')
cd "$HOME/DevTools/OpenOCD-wch/bin"
test -n "$addr" && ./openocd -f wch-riscv.cfg -c "init; halt; reset halt; load_image $D/install_iap.elf; verify_image $D/install_iap.elf; resume 0x20000000; sleep 2500; halt; dump_image $D/status.bin 0x$addr 4; reset halt; resume; shutdown"
xxd "$D/status.bin"
cd -
```

Expected `status.bin`: `17 03 00 00` (`0x00000317`). After reset, V317 enumerates in IAP mode. If an application cannot accept `Control 0x0A`, set a hardware breakpoint on `__wrap_SystemInit` via LinkE, write `0x3171a9` to `force_iap` after BSS clear, remove the breakpoint, and resume (no hardware boot button is assumed).

## OTA Updates and Bench Verification

```sh
python3 scripts/ch32_iap.py --path 8.3.1 --image build/ch32v317/probex.bin
python3 tests/ch32v317_smoke.py --path 8.3.1 /Volumes/aigo_1t/DevPkgs/wch/demo/ch32l103-probex/build/l103.elf
# Destructive recovery test fills the application region and restores the given image at the end
python3 tests/ch32v317_recovery.py --path 8.3.1 --image build/ch32v317/probex.bin
```

Pass the ELF matching the running L103 image. The smoke test compares the executable segment against target Flash before writing scratch RAM. Use `--expect-speed hs` or `--expect-speed fs` to require a specific USB speed.

Keep `probex.json` next to `probex.bin`. `scripts/ch32_iap.py` checks board identity, `profile` ID, version, layout limit, and SHA-256 before entering IAP via `Control 0x0A` (`destination=3`), then streams [LinkE-compatible IAP frames](https://github.com/ch32-riscv-ug/wch-protocols/blob/main/protocols/pc-to-link.ja.md#iap-frame) over Bulk EP `0x02`/`0x82` (`0x81` START, `0x80` WRITE, `0x82` VERIFY, `0x83` END) strictly to the selected USB physical path. The bootloader verifies every programmed byte and commits a CRC32 metadata record. Images are not cryptographically signed; flash only trusted builds.

To return to an untouched, verified application without writing, pass `--exit` instead of `--image ...`; the host first queries the V317 vendor control request `0xC0 / 0x31` to confirm exit is allowed. On any transfer failure, restart from the START frame.

### HS application measurements

The application checks RCC HCLK at boot. All four bulk endpoints enumerated at 512 B. The rebuilt FS boot image matched the previous binary byte for byte. The direct short-frame backend switches direction four times, uses assembly for header and payload at 3 MHz and above, and clocks ACK separately. The nominal 10 MHz setting took about 477 SysTick cycles per 32-bit receive loop including instrumentation (about 9.7 MHz). Pin timing was not scoped. L103 balanced replies at 2 MHz and above use per-frame ACK and grouped SRAM status checks up to 32 B.

| L103 HCLK | Highest passing setting | SRAM bytes | Median read / write kB/s |
|---:|---:|---:|---:|
| 96 MHz | 10 MHz | 12000 | 147.18 / 151.61 |
| 48 MHz | 10 MHz | 2000 | 147.08 / 151.12 |
| 24 MHz | 8 MHz | 2000 | 143.93 / 148.65 |
| 12 MHz | 4 MHz | 2000 | 113.56 / 116.42 |

The v2 bench changes the AHB divider with HSI × 12 and verifies RCC and EXTEN. Tests read ID and DMSTATUS while running, then halt and verify random scratch data over 20 rounds of synchronous transfers. Start low on unknown targets. At 24 MHz the 10 MHz setting failed. At 12 MHz, 6 MHz and above failed. On a 96 MHz target, 256 B reads/writes improved from 11.41 / 11.19 kB/s at 500 kHz on the previous firmware to 71.00 / 71.63 kB/s at the 10 MHz setting.

USART2 uses DMA1 channels 6/7 with 8 KiB per direction. At 460800 baud and above the probe briefly gates active TX requests during debug frames while RX continues. A 2 MiB random 4 Mbaud 8N1 loopback ran at 381.45 kB/s alongside 3475 ID/status pairs at the 10 MHz setting, with no mismatches, drops, UART or DMA errors. USB OUT backpressure is expected. Flash programming via the V317 verified all ten 256 B pages of the 2480 B L103 image and boot after software reset. Pass the matching ELF from the separate ch32l103-probex v2 project to the smoke test; the former in-tree v1 target project has been removed.

### Historical measurements

- **8 KiB LZ4 HC SRAM BL (`671669e`)**: Verified first two Flash pages by readback, verified full `8,288 B` decompressed SRAM image at a hardware breakpoint on `0x20000000`, two full OTA cycles, and one untouched `--exit` roundtrip.
- **OTA, recovery, and offline replay (`6549c37`)**: Verified `0.7.1` → IAP → test `0.7.2` → reinstall & restore `0.7.1`, 500 ms delayed reply read, untouched exit, invalid `ENTER_BOOTLOADER` destinations, short/out-of-order/duplicate/corrupted/premature-END frames, full-partition write, and overflow rejection. Active RISC-V stream `BUSY` rejection is covered by host C tests. `sh tests/ch32_iap/run.sh` replays 0 / 4 / 8 KiB boot extensions and interrupts every erase, 256 B write, and metadata word in simulated Flash (physical power-cut not tested). Native macOS portability checks passed after local Bash/Mach-O/timeout adaptation (skipping Arm ELF).
- **RVSWD timing and CH32L103 bench validation**: Implemented per [RVSWD signal reference](https://github.com/ch32-riscv-ug/wch-protocols/blob/main/protocols/link-to-target.ja.md#rvswd-signals). With `CH32_WIRE_TIMING=ON`, SysTick edge capture across 53 cycles measured ~`100,004 Hz` and ~`499,550 Hz` (median low/high phases `479/481` and `86/118` cycles; not probed with an oscilloscope). Under concurrent UART load, occasional `BUSY`/frame errors on side-effect-free ID (`0x7F`) and `DMSTATUS` reads are retried up to twice (`PROBEX_WCH_RETRY_STATUS_READS`); writes and potentially autoexec reads are never retried.
- **CH32L103 target (`0x10310710`)**: Shared core registers 20 KiB SRAM batching and accepts running state (`0x382` → `0xc82` without `resumeack`) on resume. Verified `CPBR=0`, running `DMSTATUS=0x30c82`, running DMI reads, halted signature/counter/SRAM save-test-restore (1-byte and 4-byte widths), two reconnects per clock step with concurrent 8,192 B CDC loopback at 115200 8N1 (zero loss or reordering), and Vendor OUT 64/128/129/2048 B + IN 64 B ZLP framing.
- **CH585 bench setup.** Enable `-DCH32_TEST_SDI=ON` in the application build. Connect PC0 to PB14, PC2 to PB15 and share ground. PC2 stays in floating input mode during SDI. The CH585 ran at 62.4 MHz from HSI and PLL. The 8 MHz SDI setting specifies the pulse timing reference.
- **CH585 results.** SDI at the 8 MHz reference and RVSWD at 500 kHz after the mode switch both passed a byte-for-byte comparison of the 2664-byte demo, randomized writes and reads of 12 KiB of SRAM, and a verified restore. The counter advanced after resume. RVSWD passed again after an SDK software reset. Cold boot after recovery, reverse switching and concurrent serial traffic remain unverified.
- **CH585 RVSWD speed sweep** (2027-01-01, 62.4 MHz HSI PLL, HS bulk MPS `512 B`). All 9 published settings passed 64 running-state `CPBR + DMSTATUS` read pairs, halted `2664 B` Flash image verification, 8 rounds of randomized `256 B` / `12000 B` scratch SRAM write/read/restore (median kB/s), and 8 rounds of `2664 B` Flash reads (median kB/s):

| RVSWD setting | 256 B SRAM R / W (kB/s) | 12000 B SRAM R / W (kB/s) | 2664 B Flash R (kB/s) |
|---:|---:|---:|---:|
| 100 kHz | 2.97 / 2.97 | 3.41 / 3.41 | 3.37 |
| 500 kHz | 14.04 / 14.06 | 16.45 / 16.47 | 16.23 |
| 1 MHz | 26.22 / 26.44 | 31.53 / 31.63 | 31.08 |
| 2 MHz | 43.78 / 44.09 | 52.39 / 52.92 | 51.55 |
| 3 MHz | 53.40 / 54.75 | 64.31 / 64.93 | 63.01 |
| 4 MHz | 61.98 / 63.15 | 73.42 / 74.75 | 72.22 |
| 6 MHz | 71.60 / 73.08 | 85.43 / 86.37 | 82.84 |
| 8 MHz | 77.80 / 79.53 | 92.85 / 94.61 | 90.74 |
| 10 MHz | 80.43 / 82.14 | 97.26 / 99.02 | 94.58 |

  The `l103` chip-ID gate in `ports/ch32v30x/wch.c` (`probex_wch_rvswd_can_batch()`) was removed to match other ports (`!narrow && tick <= 72`). After rebuilding and reflashing, CH585 still passed `1 MHz`–`10 MHz` with essentially unchanged throughput (`10 MHz` `12000 B`: `97.10 / 99.41 kB/s`, `256 B`: `81.59 / 82.83 kB/s`, Flash R: `95.97 kB/s`), because CH585 returns `DMI[0x7F] = 0x00000000`, so `wch_sram_kib(0)` returns `0` and `rd_try_wch_pair_memory()` exits before entering the `DATA0/DATA1` pair stream. Follow-up `bench.py` runs passed at both `500 kHz` and `10 MHz`.
- **L103 results.** `CH32L103DS0` §1.4.26 specifies two-wire debugging (see the [WCH-Link manual](https://img.wch.cn/uploads/file/20250122/1737510981191225.pdf#page=3)). L103 gave no valid SDI response at 100/500 kHz or 1/2 MHz. The default build advertises only RVSWD.
- **Interrupted OTA recovery**: Resetting V317 via LinkE after the 69th 60 B data packet left both BL segments identical to first install; IAP rejected a standalone END frame, re-flashed cleanly from scratch, and passed four follow-up concurrent test rounds (`419`, `398`, `1,079`, `1,087` ID/DMSTATUS pairs). Tested via reset only (cold power-cycle with isolated rails not tested).

## WCH-LinkE (CH32V305)

`PROBEX_PORT=ch32v30x -DPROBEX_BOARD=wchlinke` (dedicated board directory `boards/wchlinke/`, `profile` ID `20`, USB product `ProbeX WCH-LinkE`, serial prefix `PXWLE-`) runs ProbeX directly on **WCH-LinkE** while **preserving the factory 8 KiB IAP bootloader (`4348:55e0`)**, enabling solderless flashing and reversible recovery back to official WCH firmware.

### Build and Flash

```sh
export PATH="$HOME/DevTools/riscv32-wch-elf-gcc-15/bin:$PATH"
tc=$PWD/ports/ch32v30x/toolchain.cmake
cmake -S . -B build/wchlinke -G Ninja -DPROBEX_PORT=ch32v30x -DPROBEX_BOARD=wchlinke \
  -DCMAKE_TOOLCHAIN_FILE="$tc" -DPython3_EXECUTABLE="$(which python3)" \
  -DCH32V307_SDK_DIR=/path/to/openwch-ch32v307 \
  -DPROBEX_CHERRYUSB_DIR=/path/to/CherryUSB
cmake --build build/wchlinke --target probex

# Flash from official LinkE-RV (1a86:8010), factory IAP (4348:55e0), or running ProbeX WCH-LinkE:
python3 scripts/ch32_iap.py --path <bus.port...> --image build/wchlinke/probex.bin
```

### Hardware Mapping and Memory Constraints

- **Pins**: Target RVSWD uses `PA13` (SWDIO) / `PA14` (SWCLK), released via `GPIO_Remap_SWJ_Disable` at boot; CDC ACM bridges `USART3` (`PB10` TX / `PB11` RX, DMA1 Ch2 TX / Ch3 RX; no separate boot log UART).
- **Clock & USB**: Shares the same 8 MHz HSE probe as CH32V317. Without an external crystal, WCH-LinkE falls back to 8 MHz HSI × 18 = 144 MHz and USBHS Full-Speed (64 B bulk endpoints).
- **Factory BL compatibility**: Vector table starts at `0x08002038` with the required factory BL magic words `0x12345678` / `0x39373533` at `+0x50/+0x54`; startup transitions from zero-alias `0x00002000` to `0x0800xxxx` and clears residual PFIC IRQs left by the BL's `Software_IRQHandler`. `Control 0x0A` (`destination=3`) temporarily divides HCLK by 2 (`72 MHz` → `36 MHz ≤ 60 MHz` Flash clock), RMWs the 256 B factory config page at `0x08037F00` to set `0x08037F0D = 0xA5` (preserving all other 255 bytes), and resets into `4348:55e0`. Holding ModeS (`PC7`) while replugging also forces factory IAP in hardware.
- **Flash & SRAM budget**: Real CH32V305FBP6 silicon provides 128 KiB zero-wait Flash (`120 KiB` app space `0x08002000..0x0801FFFF`) and 32 KiB SRAM. Because CH32V30x non-zero-wait extended Flash (`>= 0x08020000`) requires Flash access clock `<= 60 MHz`, the WCH-LinkE build compiles with `-Oz -msave-restore` (keeping `wch.c` at `-O2 -mno-save-restore`) and enforces a linker assertion that the entire image fits within the 120 KiB zero-wait region (`121,871 B` measured). CDC rings are tuned to `2 KiB + 2 KiB`, vendor RX queue to `4 × 512 B`, and vendor TX slots to `2`, bringing static SRAM to `25,192 B` (`24.60 KiB`) with `7,576 B` (`7.40 KiB`) reserved for stack.

### Bench Verification (WCH-LinkE FS → CH32V317 @ 144 MHz)

Verified on WCH-LinkE (`CH32V305FBP6`, `0x30520518`, `PXWLE-CF34B15E`, USB route `8.3.4`, FS 64 B bulk): initial factory-IAP flash, hands-free `Control 0x0A` → `4348:55e0` → reflash round-trip, negative Control/framing checks, USART3 RX capture of V317 boot logs, concurrent 10 MHz RVSWD + 2 Mbaud 16 KiB TX ring-wrap (zero errors), and all 9 RVSWD speeds:

| RVSWD Rate | 256 B SRAM R / W (kB/s) | 4096 B SRAM R / W (kB/s) | 2048 B Flash R (kB/s) |
|---:|---:|---:|---:|
| 100 kHz | 3.17 / 3.18 | 3.41 / 3.40 | 3.15 |
| 500 kHz | 14.86 / 14.81 | 16.12 / 16.12 | 14.87 |
| 1 MHz | 26.67 / 26.89 | 30.34 / 30.42 | 26.89 |
| 2 MHz | 42.84 / 41.51 | 47.84 / 48.86 | 44.44 |
| 3 MHz | 51.75 / 52.42 | 57.82 / 58.94 | 52.71 |
| 4 MHz | 58.48 / 58.11 | 65.82 / 66.92 | 59.82 |
| 6 MHz | 69.19 / 70.37 | 75.45 / 76.07 | 68.93 |
| 8 MHz | 72.42 / 72.41 | 81.27 / 83.22 | 73.84 |
| 10 MHz | 74.39 / 74.44 | 84.55 / 86.67 | 76.95 |
