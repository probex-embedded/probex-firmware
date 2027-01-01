![ProbeX — Open USB protocol and portable debug firmware](firmware/docs/figures/probex-header.svg)

[简体中文](README.zh-CN.md) · [IDE & host tools](#ide-and-host-toolchain-support) · [Wire protocol](firmware/docs/ProbeX-Protocol.md) · [Porting guide](firmware/ports/template/README.md) · [Downloads](https://github.com/probex-embedded/probex-firmware/releases/latest) · [BSD-3-Clause](LICENSE)

**One USB debug probe for Arm, RISC-V, WCH, FPGAs and peripheral fixtures.**

ProbeX is an open USB debug protocol with a portable C11 firmware core. Host developers can reuse one communication layer across probes. Hardware developers can bring the core to their own MCU.

## Why ProbeX?

Embedded engineers, silicon bring-up teams, and hardware test benches often end up juggling a desk full of single-purpose tools: an Arm SWD dongle, a RISC-V JTAG/cJTAG probe, a proprietary WCH adapter, an FTDI cable for FPGAs, and a separate USB-to-UART converter.

ProbeX brings these tools together over one USB connection. The probe tells the host which features are available when it connects.

- **Six debug transports and raw scans.** Use Arm SWD / JTAG, RISC-V JTAG / two-wire cJTAG (OScan1), or WCH single-wire SDI / two-wire RVSWD. FPGA tools and custom TAP chains can use raw JTAG and cJTAG scans directly.
- **Peripherals and test fixtures.** Read target logs over USB CDC, access external NOR flash over SPI, or use GPIO for pin control, timed pulses and edge capture. [Ordered GPIO and SPI operations](firmware/docs/ProbeX-GPIO-Protocol.md) let a fixture coordinate pin changes with data transfers.
- **Efficient bulk access.** The host submits a task and the probe executes the individual bus transactions locally, reducing USB round trips for memory transfers, register snapshots, bidirectional SEGGER RTT and live sampling.

## IDE and host toolchain support

ProbeX probes work out of the box with mainstream IDEs, open-source debuggers, and the ProbeX host suite over the frozen [ProbeX V2.0 protocol](firmware/docs/ProbeX-Protocol.md):

| Tool / Integration | Target & Workflow Coverage |
|---|---|
| [**ProbeX for Keil MDK**](https://github.com/probex-embedded/probex-keil-plugin) | Native Arm Cortex-M AGDI debugger plugin for Keil µVision 5 on Windows — USB & TCP/IP discovery, CMSIS DFP / `.flm` Flash & RAM debug, non-intrusive Attach, Live Watch, Logic Analyzer waveforms via MEM-AP (no SWO pin needed), Event Recorder / RTX Viewer, SWO, and RP2350 Core 0 ETM instruction history (no external GDB server). |
| [**ProbeX Debug for VS Code**](https://github.com/probex-embedded/probex-debug-vsc-plugin) | Native Cortex-M & RISC-V debugging in VS Code with built-in ELF/DWARF engine (no GDB needed), non-intrusive Attach, live variable waveforms, SEGGER RTT, SWO/ITM, SystemView RTOS timelines, and AI collaboration. |
| [**ProbeX Insight**](https://github.com/probex-embedded/probex-insight) | Cross-platform ELF debugger workbench (Desktop + zero-install **WebUSB/WASM** WebUI) for Arm Cortex-M, RISC-V, and WCH — 7,190+ built-in Cortex-M device records, SignalWave 200 kHz live scope, RTOS views, GDB `vFlash`, and built-in MCP. |
| [**ProbeX Host Tools**](https://github.com/probex-embedded/probex-host-tools) | Portable Windows / Linux / macOS suite: `probex-desktop`, `probex-cli`, `probex-gdbserver` (standard GDB RSP for CLion / VS Code / CLI GDB), `probex-mcp` + `probexd` (AI-native hardware debugging with human approval), and standalone **SPI NOR** & **FPGA** programmers. |
| [**OpenOCD**](https://github.com/probex-embedded/openocd) (`probex-probe` branch) | Native `probex-probe` (`interface/probex-probe.cfg` for RISC-V JTAG/cJTAG & WCH SDI/RVSWD) and `probex-probe-dap` (Arm SWD/JTAG) adapter drivers with prebuilt Linux, Windows, and macOS releases. |
| [**probe-rs**](https://github.com/probex-embedded/probe-rs) (`probex-probe` branch) | Native `probex-probe` driver (`jtag`, `cjtag`, `armswd`, `armjtag`, `wchsdi`, `wchrvswd`, `wchrvswd-from-sdi`) for Rust embedded workflows and CLI flashing/debugging. |
| [**openFPGALoader**](https://github.com/probex-embedded/openFPGALoader) (`probex-probe` branch) | `openFPGALoader -c probex-probe` (legacy `-c probex` alias supported) for high-speed JTAG FPGA bitstream loading, SPI NOR programming, and Vivado XVC. |

## How one protocol serves different probes

**Discover capabilities at connection time.** The host queries available interfaces, clock rates and transfer limits. An onboard RISC-V probe and a general-purpose probe with peripheral interfaces share session management, request matching and error handling.

**Extend the protocol through tunnels.** Each logical tunnel has its own identifier, version and command set. Firmware can [advertise a custom tunnel and provide a handler](firmware/src/protocol/tunnel_dispatch.c) for a new peripheral. Existing clients can keep using the tunnels they know. See the [wire specification](firmware/docs/ProbeX-Protocol.md) to build a host client.

## Measured Performance Highlights

These measurements use reference hardware and report USB payload throughput. Results vary by probe, target, clock and access method. WCH figures use a reference EVK. The SDI frequency is a timing reference.

![ProbeX USB Measured Throughput Benchmarks](firmware/docs/figures/probex-throughput-en.svg)

| Workload | Interface & Clock | Measured Result | Notes |
|---|---|---|---|
| **Raw Bitstream Scan** | 30 MHz | **3.48 MB/s** (4-wire JTAG) · **1.06 MB/s** (2-wire cJTAG) | High-speed FPGA bitstream loading and raw TAP scanning |
| **Arm SRAM & SEGGER RTT** | 30 MHz | SWD **2.32 / 2.31 MB/s** · JTAG **2.00 / 1.99 MB/s** | SWD SEGGER RTT reaches **2.01 / 1.96 MB/s** (Up/Down) |
| **Pico 2 · USB FS · SRAM read / write** | 30 MHz | SWD **1.069 / 0.881 MB/s** · JTAG **1.069 / 0.880 MB/s** | STM32F103ZET6, two queued 4 KiB requests, including USB |
| **Pico 2 · USB FS · Periodic sampling** | 30 MHz | SWD **200 kSa/s** · JTAG **250 kSa/s** | One 32-bit variable, nearly 6 million samples per run with zero loss |
| **AG32 FPGA · USB FS · SRAM read / write** | 20 MHz | SWD **1.017 / 0.905 MB/s** · JTAG **1.020 / 0.905 MB/s** · RVSWD **622 / 625 kB/s** | Single-core `AG32VF407` + 1,576-LUT on-chip FPGA (`STM32F103ZET6` / `CH32V467`), including USB |
| **AG32 FPGA · USB FS · Paced sampling (`0x10`)** | 20 MHz | SWD **200 kSa/s** uncompressed (**0.00 ns** HW grid jitter) · up to **300 kSa/s** adaptive | 80 MHz FPGA hardware loop + 512w M9K FIFO (`12.5 ns` STM32 64 MHz DWT stdev, zero loss) |
| **RISC-V Memory & SEGGER RTT** | 30 MHz | 4-wire JTAG **1.85 / 1.82 MB/s** · cJTAG **627 / 628 kB/s** | 4-wire JTAG SEGGER RTT reaches **1.47 / 1.49 MB/s** (Up/Down) |
| **WCH QingKe Debug** | 24 MHz / 10 MHz | RVSWD **700.6 kB/s** (CH32X315) · SDI **76.6 kB/s** | Supports live in-session SDI → RVSWD switch |
| **16-register snapshots** | 30 MHz | Arm SWD **518 µs** · Arm JTAG **517 µs** · RISC-V JTAG **584–632 µs** | Arm results are median times for one batch of Cortex-M R0–R15 reads on akaLink Lite |
| **Free-running capture** | 30 MHz | SWD **381,100 samples/s** · RISC-V JTAG **202,847 samples/s** | One 4 B word per sample. Four discontiguous RISC-V regions totaling 16 B reached **49,536 sets/s** |

## Supported hardware

| Board | Debug and peripherals | Wiring and updates |
|---|---|---|
| **HSLink Pro v1.0 / v1.2.1 / v1.3.1** | All six transports, nRESET, SPI, UART | VTref 1.7–5.0 V. Keep CherryUF2 |
| **HPM5301EVK Lite** | All six transports, SPI, GPIO, UART | Fixed 3.3 V, TinyUF2 or XIP |
| **HPM5300EVK** | All six transports, SPI, GPIO, UART | Fixed 3.3 V, TinyUF2 or XIP |
| **ProbeX OB** (`HPM5100EVKRevB`) | RISC-V JTAG / cJTAG, UART | Onboard probe, TinyUF2 |
| **akaLink Lite** | All six transports, nRESET, UART | UART shares TDI/TDO pins, TinyUF2 |
| **akaLink Pro A.0** | Lite features plus nTRST and a receive-only log UART | Shares the Lite loader and app. The app enables 5 V on J103.19 |
| [**Raspberry Pi Pico 2 (RP2350)**](firmware/ports/rp2350/README.md) | Arm SWD / JTAG, RISC-V JTAG / cJTAG, WCH SDI / RVSWD | Fixed 3.3 V, nRESET, UART0, USB Full Speed · BOOTSEL, standalone UF2 |
| [**MCU-Link Base PA6 (dual-core LPC55S69)**](firmware/ports/lpc55s69/README.md) | Arm SWD / JTAG, Arm SWO, RISC-V JTAG / cJTAG (OScan1), Raw JTAG | VTref level shifting, nRESET, UART, USB HS · J3 ISP, BIN / HEX / [UF2](firmware/ports/lpc55s69/uf2/README.md) (OScan1 tested offline) |
| [**Raspberry Pi Pico 1 (RP2040)**](firmware/ports/rp2040/README.md) ([简体中文](firmware/ports/rp2040/README.zh-CN.md)) | Arm SWD / JTAG, RISC-V JTAG / cJTAG, WCH SDI (10 MHz) / RVSWD (25 MHz) | Fixed 3.3 V, nRESET, UART0, USB Full Speed · BOOTSEL, standalone UF2 |
| [**AGM AG32 (`AG32VF303` / `VF407` / `VH407`)**](firmware/ports/ag32/README.md) ([Quickstart](firmware/ports/ag32/QUICKSTART.md)) | Arm SWD / JTAG, RISC-V JTAG / cJTAG (OScan1, 4 MHz), WCH SDI / RVSWD | Fixed 3.3 V, nRESET, UART0, USB Full Speed · 2K-LUT on-chip FPGA (16-pad header crossbar + zero-SDK remap, or 0-LUT GPIO fallback), `L48` / `Q32` / `L100` single-file `.bin` |
| [**WCH CH32V317**](firmware/ports/ch32v30x/README.md) ([简体中文](firmware/ports/ch32v30x/README.zh-CN.md)) | WCH RVSWD (100 / 500 kHz + 1 / 2 / 3 / 4 / 6 / 8 / 10 MHz), USART2 CDC DMA (4 Mbaud) | Fixed 3.3 V, 144 MHz, USB HS/FS (FS only without HSE, IAP FS) · 8 KiB LZ4 HC SRAM IAP bootloader (`0x08002000` app base, LinkE-compatible USB IAP OTA) |
| [**WCH-LinkE (`CH32V305`)**](firmware/ports/ch32v30x/README.md#wch-linke-ch32v305) ([简体中文](firmware/ports/ch32v30x/README.zh-CN.md#wch-linke-ch32v305)) | WCH RVSWD (100 / 500 kHz + 1 / 2 / 3 / 4 / 6 / 8 / 10 MHz), USART3 CDC DMA (4 Mbaud) | Fixed 3.3 V, 144 MHz HSI, USB FS · Preserves factory 8 KiB IAP bootloader (`4348:55e0`, `0x08002000` app base, ≤120 KiB zero-wait Flash) |

## Turn a Pico 2 into a debug probe

Pico 2 is the first ProbeX board with **USB Full Speed (12 Mbit/s)**. Three wires are enough for SWD on a 3.3 V STM32 board.

1. Download `ProbeX-Pico2-RP2350.uf2` and its `.sha256` file from [Releases](https://github.com/probex-embedded/probex-firmware/releases).
2. Hold BOOTSEL while plugging in USB, release the button and drag the UF2 onto the new drive. The board reboots as **ProbeX Pico 2**.
3. Power the target separately. Connect GND to GND, GP3 to SWDIO and GP4 to SWCLK. See the [pinout for JTAG, WCH and UART](firmware/ports/rp2350/README.md#接线).

## Turn an AG32 into an FPGA-accelerated debug probe

AG32 (`AG32VF303` / `AG32VF407` / `AG32VH407`, `AGRV2K` die) pairs a single-core RV32IMAFC MCU with a 2,112-LUT / 4-M9K on-chip FPGA. Prebuilt bitstreams for **LQFP48 (`L48`)**, **QFN32 (`Q32`)**, and **LQFP100 (`L100`)** are embedded directly into a single `probex.bin` (fits inside `256 KiB` `AG32VF303` Flash) — **no AGM Supra, AgRV SDK, or C compiler required**.

1. Download `ProbeX-AG32.zip` from [Releases](https://github.com/probex-embedded/probex-firmware/releases) (or the `ProbeX-AG32-*` CI artifact) for `ProbeX-AG32-{l48,q32}-tcx-fpga.bin`, [`ag32_pinmap.py`](firmware/ports/ag32/ag32_pinmap.py), and [`ag32_dap_flash.cfg`](firmware/ports/ag32/ag32_dap_flash.cfg). For a TCX build use `-DAG32_TCX=ON -DAG32_PACKAGE=l48`. Replace `l48` with `q32` for the 32-pin board.
2. Flash to `0x80000000` using any CMSIS-DAP + stock OpenOCD (`openocd -f ag32_dap_flash.cfg ...`), USB-TTL via ROM UART0 ISP (`ag32_pinmap.py --flash uart`), or `probe-rs`. On cold boot the MCU auto-loads the embedded FPGA bitstream and enumerates as **ProbeX AG32 FPGA** (`PXAG-...`).
3. Need custom header pins without Supra or a compiler? Patch any of the 16 header pads directly in the `.bin` (and optionally flash in one step) with `ag32_pinmap.py`, override `-DAG32_PIN_*` in CMake, or select `gpio-allpins` for the 0-LUT 200 MHz ITIM GPIO fallback. See the [**Zero-SDK Quickstart**](firmware/ports/ag32/QUICKSTART.md), [full AG32 port guide](firmware/ports/ag32/README.md) ([简体中文](firmware/ports/ag32/README.zh-CN.md)), and [open-source FPGA RTL](fpga/ag32_fpga/README.md).

## HPM quick start

1. Check your model, voltage levels and bootloader in the [board and wiring guide](firmware/README.md).
2. Download the image bundle from the [latest release](https://github.com/probex-embedded/probex-firmware/releases/latest) and verify its checksum.
3. If the matching UF2 loader is installed, enter bootloader mode, copy the correct `.uf2` file to the mounted drive and wait for reboot. Use only UF2 application updates on HSLink Pro. Writing an XIP image overwrites the existing bootloader.

## Automated builds

Choose a branch in [Build firmware](https://github.com/probex-embedded/probex-firmware/actions/workflows/firmware.yml) and select **Run workflow**. Download the artifact for your board, extract it and run `sha256sum -c *.sha256`.

- **Pico 2** — `ProbeX-Pico2-RP2350` contains the UF2 and its checksum.
- **Pico 1** — `ProbeX-Pico1-RP2040` contains the standalone RP2040 UF2 and its checksum. See [Pico 1 port guide](firmware/ports/rp2040/README.md) ([简体中文](firmware/ports/rp2040/README.zh-CN.md)).
- **MCU-Link Base PA6** — `ProbeX-MCU-Link-PA6` contains the standalone UF2 update, the factory installation ZIP (`pa6-factory.bin`), and their checksums, verified with dual-core offline emulation tests. See [PA6 guide](firmware/ports/lpc55s69/README.md) and [UF2 update guide](firmware/ports/lpc55s69/uf2/README.md).
- **AG32 (Linux & Windows CI)** — `ProbeX-AG32-*` builds 10 single-file `.bin` images (`l100`, `l48`, `q32`, `l48-tcx`, and `q32-tcx` in both `fpga` and `gpio-allpins` 0-LUT modes) plus `ag32_pinmap.py`, `ag32_dap_flash.cfg`, and quickstart guides on `ubuntu-24.04` and `windows-latest`, verifying `<= 256 KiB` Flash, `<= 12 KiB` ITIM, `.text.sram` placement, and binary pin-patching roundtrips.
- **HPM53xx** — `ProbeX-HPM53xx-…-images` contains the image ZIP and its checksum. The ZIP includes seven applications, four bootloaders and per-file checksums.

Firmware changes on pull requests and the default branch trigger builds. Artifacts expire after 30 days. Pushing a new `vMAJOR.MINOR.PATCH` tag sets the firmware version and publishes the HPM53xx ZIP, Pico 2 UF2, Pico 1 UF2, MCU-Link Base PA6 UF2/ZIP, AG32 ZIP and their SHA-256 checksums to GitHub Releases.

## Bring ProbeX to another MCU

The [shared core](firmware/src/) handles sessions, command routing and target operations for Arm, RISC-V and WCH. A port supplies timing, interrupts and USB support through the [platform interface](firmware/src/pal/probex_pal.h). The [board interface](firmware/boards/board_hal.h) controls pins, electrical capabilities and scan operations.

Build the core as a static library with the [template port](firmware/ports/template/README.md). Set `CHERRYUSB_DIR` to a local CherryUSB checkout. This build needs no board SDK.

```sh
cmake -S firmware -B firmware/build/core -G Ninja \
  -DPROBEX_PORT=template -DPROBEX_CHERRYUSB_DIR="$CHERRYUSB_DIR"
cmake --build firmware/build/core --target probex_core
```

See the [Cortex-M7 example](firmware/ports/cortex_m7/README.md) for a cross-build. Run `./scripts/check_portability.sh` from `firmware/` to check feature combinations and run offline tests.
