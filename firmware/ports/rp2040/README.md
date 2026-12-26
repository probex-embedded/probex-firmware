# Using Raspberry Pi Pico 1 (RP2040) as a ProbeX Debug Probe

[简体中文](README.zh-CN.md)

Raspberry Pi Pico 1 (RP2040, dual Cortex-M0+ @ 125 MHz, 264 KiB SRAM) brings ProbeX to USB Full Speed with standalone drag-and-drop UF2 flashing. All six ProbeX debug transports—Arm SWD / JTAG, RISC-V JTAG / cJTAG (OScan1), and WCH SDI / RVSWD—run up to 25 MHz, with Core 1 hardware-paced `0x10` live streaming over USB FS.

## Flashing

1. Build `probex.uf2` (see [Build](#build)) or download `ProbeX-Pico1-RP2040.uf2` and verify its `.sha256` checksum.
2. Back up any existing firmware on your Pico 1. Hold **BOOTSEL** while plugging in USB, then release the button.
3. Copy the `.uf2` file onto the mounted `RPI-RP2` drive. Pico 1 reboots automatically as **ProbeX Pico** (`PXP1-...`, profile `pico1`, ID `8`).

You can also reboot into BOOTSEL over USB via the Control tunnel `ENTER_BOOTLOADER` (`0x0A`, body `0x02`) without pressing the button.

## Wiring

**3.3 V logic only.** Power the target board separately and share a common `GND` with Pico 1. Pico 1 has no VTref sensing, level shifters, or over-voltage protection. Use the main header pins below (the 3-pin SWD header at the bottom of the Pico debugs the RP2040 itself).

| Pico 1 | Header Pin | Target |
|---|---|---|
| GP0 / UART0 TX | 1 | RX |
| GP1 / UART0 RX | 2 | TX |
| GND | 3 / 8 / 13 / 18 / 23 / 28 / 38 | GND |
| GP2 | 4 | JTAG TDI |
| GP3 | 5 | SWDIO / JTAG TMS / cJTAG TMSC / WCH SWIO |
| GP4 | 6 | SWCLK / JTAG TCK / cJTAG TCKC / RVSWD SWCLK |
| GP5 | 7 | JTAG TDO |
| GP6 | 9 | Optional nRESET (open-drain; target pull-up required) |

## Supported Interfaces and Clocks

All scan engines use pure-integer rounded PIO clock dividers (`clkdiv = round(cpu_hz * 256 / (sm_cycles * hz)) / 256`) at 125 MHz (`cpu_hz = 125,000,000`) for exact 0%-error integer rates up to 25 MHz.

- **Arm SWD (`pio0` SM0, GP3/GP4)**: `100 kHz`, `500 kHz`, `1–12 MHz`, `15`, `20`, `25 MHz` (4 SM cycles/bit).
  - `≤ 8 MHz`: rising-edge early sampling (`swd_offset_early`) with 2-cycle GPIO input synchronizer.
  - `9–15 MHz`: 1-SM-cycle delayed sampling with 2-cycle input synchronizer.
  - `20–25 MHz`: delayed sampling with `input_sync_bypass` on GP3.
- **Arm JTAG & RISC-V 4-Wire JTAG (`pio0` SM0, GP2/GP3/GP4/GP5)**: same 17 clock steps up to `25 MHz`.
  - `0.1–20 MHz`: 4 SM cycles/TCK (`more`, 1 SM cycle after rising edge); `input_sync_bypass` on GP5 above 15 MHz.
  - `25 MHz`: 5 SM cycles/TCK falling-edge late sampling (`jtag_offset_late`) with `input_sync_bypass`.
- **RISC-V cJTAG OScan1 (`pio1` SM0, GP3/GP4)**: same 17 TCKC clock steps up to `25 MHz`; `early` through 8 MHz, 5-cycle falling-edge `oscan1_late` at 25 MHz, `input_sync_bypass` above 15 MHz.
- **WCH SDI (`pio1` SM0, GP3 open-drain)**: 100–900 kHz in 100 kHz steps, 125/250/750 kHz, and 1–10 MHz integer steps (dynamically shares `pio1` SM0 with OScan1).
- **WCH RVSWD (`pio1` SM0, GP3/GP4)**: 100–900 kHz, 125/250/750 kHz, and `1–6, 8, 9, 10, 12, 15, 18, 20, 25 MHz`; `wch_rvswd_early` through 8 MHz and 5-cycle falling-edge `wch_rvswd_late` at 25 MHz.
- **CDC UART0 (GP0/GP1)**: foreground-polled USB CDC ACM bridge (default 115200 8N1, assert DTR to read). SPI and GPIO fixture tunnels are not enabled on Pico 1.

## Measured Hardware Results

Verified on Raspberry Pi Pico 1 (`125 MHz`, USB Full Speed):

- **LCTECH STM32F407VET6 (168 MHz, SWD)**:
  - All 17 SWD clock steps (`0.1–25 MHz`, covering `early+sync`, `delay+sync`, `delay+bypass`) passed 30/30 `PROBE_SWD`, 10/10 `DAP_BATCH`, 10/10 1 KiB and 4 KiB Flash bursts, and SRAM write/readback.
  - Core 1 25 MHz `ARM_OP_SAMPLE_STREAM` (`0x10`) on `DWT->CYCCNT` (`0xE0001004`):
    - `65,536` samples (`enc=4`, 300 kHz grid): **247.3 kS/s** sustained, 256/256 blocks IEEE CRC32 pass, `0` drops, `0` misses, `0` grid exceptions, measured target SYSCLK = **`167.9984 MHz`**.
    - `16,384` samples (`enc=4`, `pcode=1` fast grid): **285.4 kS/s** sustained, 64/64 blocks CRC32 pass, `0` drops.
    - `8,192` samples (`enc=5`, raw values): **205.0 kS/s**, 32/32 blocks CRC32 pass.
    - `4,096 × 4` simultaneous DWT lanes (`sel=0xF`, `enc=3`, 100 kS/s/lane): **376.9 kW/s**, 64/64 lane-blocks CRC32 pass, `0` drops.
- **Renesas RA6E2 (200 MHz Cortex-M33, SWD)**:
  - `DPIDR` (`0x6BA02477`) passed 20/20 across all three SWD PIO sampling regimes (`early+sync`, `delay+sync`, `delay+bypass`) up to 25 MHz.

## Build

Run from the repository root with CMake, Ninja, Python 3, Arm GNU Toolchain (`arm-none-eabi-gcc`), Pico SDK 2.2.0, picotool 2.2.0, and CherryUSB:

```sh
mkdir -p firmware/build/deps
git clone --depth 1 --branch 2.2.0 https://github.com/raspberrypi/pico-sdk.git firmware/build/deps/pico-sdk
git clone https://github.com/cherry-embedded/CherryUSB.git firmware/build/deps/CherryUSB
git -C firmware/build/deps/CherryUSB checkout b6076abe8b1ebd38416ceed27b30d9533f870970
cmake -S firmware -B firmware/build/pico1 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DPROBEX_PORT=rp2040 -DPICO_SDK_PATH="$PWD/firmware/build/deps/pico-sdk" \
  -DPROBEX_CHERRYUSB_DIR="$PWD/firmware/build/deps/CherryUSB"
cmake --build firmware/build/pico1
```

Pass `-Dpicotool_DIR=/path/to/lib/cmake/picotool` for offline builds. Output UF2: `firmware/build/pico1/probex.uf2`.

## Port Architecture Notes

- **Memory layout (`pico1.cmake`)**: Unlike RP2350's 524 KiB SRAM (`copy_to_ram`), RP2040 has 264 KiB total SRAM (4 KiB `SCRATCH_X` + 12 KiB `SCRATCH_Y` + 248 KiB main RAM) and a 16 KiB XIP cache. `pico1.cmake` keeps cold protocol and target code size-optimized (`-Os`) in XIP Flash, places all real-time USB (`usb.c` + `USBD_IRQHandler`), PIO wire engines, Core 1 worker, and `arm_stream_run` hot paths at `-O2` in SRAM (`.time_critical*`), and reserves 12 KiB at the top of `SCRATCH_Y` for Core 0's stack.
- **USB DCD (`ports/rp2040/usb.c`)**: Double-buffered EP1 IN (`0x81`) and EP2 OUT (`0x02`) in RP2040 USB DPRAM (+0 and +128 bytes inside CherryUSB's 1024-byte reservation), sampling `buf_cpu_should_handle` before acknowledging `buf_status` in `vendor_buffer_irq`.
- **Core 1 worker & `0x10` streaming (`arm_worker.c`, `arm_stream.c`)**: Core 0 wakes Core 1 via Multicore FIFO (`SIO_IRQ_PROC1`), while Core 1 signals completion via `__sev()` and receives USB reset aborts via `SIO_IRQ_PROC1` (instead of RP2350 hardware doorbells). Core 1 timestamps `0x10` streams with its private 125 MHz SysTick (`period = 1250`, 32 block slots for single-word captures / 8 slots for 4-lane vector captures).
- **125 MHz sampling threshold (`boards/pico1/scan_fifo.h`)**: `SAMPLE_EARLY_MAX_HZ` is set to `8000000U` (scaled from Pico 2's 150 MHz `6 MHz` threshold) so `7–8 MHz` delayed sampling (`+15..+24 ns` after clock rise at 125 MHz) stays in the clean rising-edge early window rather than colliding with target SWDIO transition edges.

## Verification Scripts

- Offline PIO sampling simulation (cycles, direction, and sampling offsets):
  ```sh
  python3 firmware/tests/pico1_pio_sampling_test.py firmware/build/pico1/pioasm-install/pioasm/pioasm
  ```
- Live USB / unloaded protocol smoke test (with target disconnected):
  ```sh
  python3 firmware/tests/pico1_usb_smoke.py
  python3 firmware/tests/pico1_usb_smoke.py --oscan1 --wch-unconnected
  ```
