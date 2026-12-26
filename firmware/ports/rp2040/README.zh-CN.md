# 用 Raspberry Pi Pico 1 (RP2040) 做 ProbeX 调试器

[English](README.md)

Raspberry Pi Pico 1（RP2040，双核 Cortex-M0+ @ 125 MHz，264 KiB SRAM）可直接刷入独立 UF2 固件作为 ProbeX USB 全速调试器使用，支持全部六种调试传输——Arm SWD / JTAG、RISC-V JTAG / cJTAG（OScan1）、WCH 单线 SDI / 双线 RVSWD（最高 25 MHz），以及 Core 1 硬件节拍 `0x10` 实时采样。

## 刷入固件

1. 按[构建](#构建)自行编译 `probex.uf2`（或从构建产物获取 `ProbeX-Pico1-RP2040.uf2` 并校验 `.sha256`）。
2. 如果 Pico 1 内有需保留的程序，请先备份。按住 **BOOTSEL** 插入 USB，再松开按键。
3. 将 `.uf2` 文件拖入新出现的 `RPI-RP2` 启动盘。写入完成后 Pico 1 会自动重启，电脑上识别出 **ProbeX Pico**（序列号以 `PXP1-` 开头，Profile 为 `pico1` / ID `8`）。

日常升级也可通过 Control 隧道发送 `ENTER_BOOTLOADER`（`0x0A`，载荷 `0x02`）免按键进入 BOOTSEL。

## 接线

仅限 **3.3 V 逻辑电平**，目标板请独立供电并与 Pico 1 共地。Pico 1 无 VTref 检测、电平转换或过压保护。下表为主排针定义（板尾 3 针 SWD 口用于调试 Pico 1 自身）：

| Pico 1 引脚 | 排针脚号 | 目标板 |
|---|---|---|
| GP0 / UART0 TX | 1 | RX |
| GP1 / UART0 RX | 2 | TX |
| GND | 3 / 8 / 13 / 18 / 23 / 28 / 38 | GND |
| GP2 | 4 | JTAG TDI |
| GP3 | 5 | SWDIO / JTAG TMS / cJTAG TMSC / WCH SWIO |
| GP4 | 6 | SWCLK / JTAG TCK / cJTAG TCKC / RVSWD SWCLK |
| GP5 | 7 | JTAG TDO |
| GP6 | 9 | 可选 nRESET（开漏输出，需目标侧上拉） |

## 接口与时钟

所有 PIO 扫描引擎在 125 MHz 主频下均采用纯整数四舍五入分频（`clkdiv = round(125M × 256 / (sm_cycles × hz)) / 256`），0.1 ~ 25 MHz 整数档位均为 0% 理论频偏：

- **Arm SWD（`pio0` SM0，GP3/GP4）**：支持 `100 kHz`、`500 kHz`、`1–12 MHz`、`15`、`20`、`25 MHz`（每 bit 占 4 个 SM 周期）。
  - `≤ 8 MHz`：上升沿提前采样（`swd_offset_early`）+ 2 级输入同步器。
  - `9–15 MHz`：上升沿后延迟 1 个 SM 周期采样 + 2 级输入同步器。
  - `20–25 MHz`：延迟采样并旁路 GP3 输入同步器（`input_sync_bypass`）。
- **Arm JTAG 与 RISC-V 四线 JTAG（`pio0` SM0，GP2/GP3/GP4/GP5）**：同样支持全部 17 个时钟档位至 `25 MHz`。
  - `0.1–20 MHz`：4 SM 周期/TCK（`more` 上升沿后 1 周期采样）；高于 15 MHz 旁路 GP5 输入同步器。
  - `25 MHz`：5 SM 周期/TCK 下降沿采样（`jtag_offset_late`）+ 旁路输入同步器。
- **RISC-V cJTAG OScan1（`pio1` SM0，GP3/GP4）**：支持全部 17 档 TCKC 至 `25 MHz`；≤8 MHz 使用 `early`，25 MHz 切 5 周期下降沿采样 `oscan1_late`，高于 15 MHz 旁路同步器。
- **WCH SDI（`pio1` SM0，GP3 开漏）**：支持 100–900 kHz（100 kHz 步进）、125/250/750 kHz 及 1–10 MHz 整数档（与 OScan1 动态复用 `pio1` SM0）。
- **WCH RVSWD（`pio1` SM0，GP3/GP4）**：支持 100–900 kHz、125/250/750 kHz 及 `1–6、8、9、10、12、15、18、20、25 MHz`；≤8 MHz 使用 `wch_rvswd_early`，25 MHz 切 5 周期下降沿 `wch_rvswd_late`。
- **CDC 虚拟串口（UART0，GP0/GP1）**：前台轮询桥接（默认 115200 8N1，打开 DTR 接收）。Pico 1 暂未启用 SPI 与 GPIO 夹具隧道。

### 统一 PIO 采样点规则

Pico 1 所有扫描引擎共用 `firmware/boards/pico1/scan_fifo.h` 中的两个阈值：
`SAMPLE_EARLY_MAX_HZ = 8,000,000`、`SAMPLE_LATE_MIN_HZ = 25,000,000`。常规档位每 bit 占 4 个 SM 周期
（25 MHz 的下降沿 `late` 引擎占 5 个 SM 周期），分频器均按四舍五入整数计算，0.1–25 MHz 整数档 0% 理论频偏。

| 协议 / PIO 引擎 | 时钟范围 | 采样模式与偏移 | 输入同步器 | 实测/验证状态 |
|---|---|---|---|---|
| **Arm SWD**（`swd`，`pio0`） | 100 kHz、500 kHz、1–8 MHz | `early`：上升沿提前采样（`swd_offset_early`） | 2 级同步 | **实机通过**：STM32F407VET6 & RA6E2 30/20 次全过 |
| **Arm SWD**（`swd`，`pio0`） | 9–12、15 MHz | `delay`：上升沿后 1 个 SM 周期（`more`） | 2 级同步 | **实机通过**：STM32F407VET6 30/30 探测 + 10/10 突发 |
| **Arm SWD**（`swd`，`pio0`） | 20、25 MHz | `delay`：上升沿后 1 个 SM 周期（`more`） | **旁路**（>15 MHz） | **实机通过**：STM32F407VET6 30/30 探测 + 10/10 4 KiB 突发 |
| **Arm JTAG**（`jtag`，`pio0`） | 100 kHz、500 kHz、1–12、15 MHz | `more`：上升沿后 1 个 SM 周期 | 2 级同步 | PIO 仿真 + 空载波形全过（暂缺 JTAG 目标板） |
| **Arm JTAG**（`jtag`，`pio0`） | 20 MHz | `more`：上升沿后 1 个 SM 周期 | **旁路** | PIO 仿真 + 空载波形全过 |
| **Arm JTAG**（`jtag`，`pio0`） | 25 MHz | `late`：5 SM 周期/TCK，**下降沿采样**（`jtag_offset_late`） | **旁路** | PIO 仿真 + 空载波形全过 |
| **RISC-V cJTAG OScan1**（`oscan1*`，`pio1`） | 100 kHz、500 kHz、1–8 MHz | `early`：上升沿提前采样（`oscan1_offset_early`，每 bit 3 个 TCKC 槽） | 2 级同步 | PIO 仿真 + 空载 17 档 OScan1 冒烟通过 |
| **RISC-V cJTAG OScan1**（`oscan1*`，`pio1`） | 9–12、15 MHz | `more`：上升沿后 1 个 SM 周期 | 2 级同步 | PIO 仿真 + 空载冒烟通过 |
| **RISC-V cJTAG OScan1**（`oscan1*`，`pio1`） | 20 MHz | `more`：上升沿后 1 个 SM 周期 | **旁路** | PIO 仿真 + 空载冒烟通过 |
| **RISC-V cJTAG OScan1**（`oscan1_late`，`pio1`） | 25 MHz | `late`：5 SM 周期/TCKC，**下降沿采样** | **旁路** | PIO 仿真 + 空载冒烟通过 |
| **WCH RVSWD**（`wch_rvswd_early`，`pio1`） | 100–900 kHz、125/250/750 kHz、1–8 MHz | `early`：上升沿采样，普通/窄回复 | 2 级同步 | PIO 仿真 + 空载 27 档 RVSWD 冒烟通过 |
| **WCH RVSWD**（`wch_rvswd`，`pio1`） | 9–12、15、18 MHz | 普通：上升沿后 1 个 SM 周期 | 2 级同步 | PIO 仿真 + 空载冒烟通过 |
| **WCH RVSWD**（`wch_rvswd`，`pio1`） | 20 MHz | 普通：上升沿后 1 个 SM 周期 | **旁路** | PIO 仿真 + 空载冒烟通过 |
| **WCH RVSWD**（`wch_rvswd_late`，`pio1`） | 25 MHz | `late`：5 SM 周期/bit，**下降沿采样** | **旁路** | PIO 仿真 + 空载冒烟通过 |
| **WCH SDI**（`wch_sdi`，`pio1`） | 100–900 kHz、125/250/750 kHz、1–10 MHz | 每基准周期 8 个 SM 周期，开漏脉宽编码 | N/A | PIO 仿真 + 空载 22 档 SDI 冒烟通过 |
| **Core 1 `0x10` 实时流** | 25 MHz SWD（`mem_swd`） | PIO 硬件节拍 banked MEM-AP 读 + 125 MHz SysTick 网格 | **旁路**（>15 MHz） | **实机通过**：STM32F407VET6 64k 样本 247 kS/s，0 丢包，CRC32 全过 |
| **Core 1 `0x10` 实时流** | 25 MHz JTAG（`mem_jtag`） | PIO 硬件节拍 JTAG-DP APACC，TDO 下降沿采样 | **旁路**（>15 MHz） | PIO 仿真通过；待接 JTAG 目标板实测 |

## 实机实测结果

测试平台：Raspberry Pi Pico 1（125 MHz，USB 全速）：

- **立创天空星 STM32F407VET6（168 MHz，SWD）**：
  - 全部 17 个 SWD 频率档位（`0.1–25 MHz`，完整覆盖 `early+sync`、`delay+sync`、`delay+bypass` 三档采样模式）均通过 30/30 次 `PROBE_SWD`、10/10 次 `DAP_BATCH`、10/10 次 1 KiB / 4 KiB Flash 突发读及 SRAM 读写校验。
  - Core 1 25 MHz `ARM_OP_SAMPLE_STREAM`（`0x10`）采集 `DWT->CYCCNT`（`0xE0001004`）：
    - `65,536` 样本（`enc=4`，300 kHz 网格）：持续 **247.3 kS/s**，256/256 块 IEEE CRC32 全通过，`0` 丢包、`0` 漏采、`0` 网格异常，实测目标主频 **`167.9984 MHz`**。
    - `16,384` 样本（`enc=4`，`pcode=1` 高速档）：持续 **285.4 kS/s**，64/64 块 CRC32 全通过，`0` 丢包。
    - `8,192` 样本（`enc=5` 原始未压缩）：**205.0 kS/s**，32/32 块 CRC32 全通过。
    - 4 通道同时采 DWT（`sel=0xF`，`enc=3`，单路 100 kS/s）：**376.9 kW/s**，64/64 通道块 CRC32 全通过，`0` 丢包。
- **瑞萨 RA6E2（200 MHz Cortex-M33，SWD）**：
  - `DPIDR`（`0x6BA02477`）在全部三档 SWD PIO 采样模式（`early+sync`、`delay+sync`、`delay+bypass`）最高至 25 MHz 均 20/20 通过。

## 构建

在仓库根目录执行。需准备 CMake、Ninja、Python 3、Arm GNU Toolchain（`arm-none-eabi-gcc`）、Pico SDK 2.2.0、picotool 2.2.0 与 CherryUSB：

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

离线构建时可额外传入 `-Dpicotool_DIR=/path/to/lib/cmake/picotool`。生成的固件位于 `firmware/build/pico1/probex.uf2`。

## 移植实现要点

- **内存布局（`pico1.cmake`）**：RP2040 共有 264 KiB SRAM（4 KiB `SCRATCH_X` + 12 KiB `SCRATCH_Y` + 248 KiB 主 RAM）与 16 KiB XIP Cache。冷路径协议解析与目标代码采用 `-Os` 留在 Flash XIP 执行，所有实时热路径（USB 驱动及 `USBD_IRQHandler`、PIO 扫描引擎、Core 1 worker 与 `arm_stream_run`）以 `-O2` 放入 SRAM（`.time_critical*`），并将 `SCRATCH_Y` 的 12 KiB 保留给 Core 0 栈。
- **USB 驱动（`ports/rp2040/usb.c`）**：EP1 IN（`0x81`）与 EP2 OUT（`0x02`）启用 RP2040 硬件双缓冲（位于 CherryUSB 1024 B DPRAM 预留区的 +0 和 +128 B），在 `vendor_buffer_irq` 中先读取 `buf_cpu_should_handle` 再清 `buf_status`。
- **双核协作与 `0x10` 实时流（`arm_worker.c`、`arm_stream.c`）**：使用 Multicore FIFO（`SIO_IRQ_PROC1`）替代 RP2350 硬件门铃完成 Core 0→Core 1 唤醒与 USB 复位急停，Core 1 通过 `__sev()` 通知完成，并使用独立的 125 MHz SysTick（`period = 1250`，单字 32 块槽位 / 4 通道 8 块槽位）驱动 `mem_swd` / `mem_jtag` 采样。
- **125 MHz 采样阈值缩放（`boards/pico1/scan_fifo.h`）**：由于 Pico 1 主频（125 MHz）较 Pico 2（150 MHz）低 20%，原 `6 MHz` 阈值下 7 MHz 延迟采样会落入 `+16~+24 ns` 的目标 SWDIO 跳变沿窗口。Pico 1 将 `SAMPLE_EARLY_MAX_HZ` 调整为 `8000000U`，使 7–8 MHz 稳定落在上升沿提前采样窗口内。

## 测试脚本

- 离线 PIO 采样时序仿真（核对周期数、方向切换与采样偏移）：
  ```sh
  python3 firmware/tests/pico1_pio_sampling_test.py firmware/build/pico1/pioasm-install/pioasm/pioasm
  ```
- 实机 USB 与空载协议冒烟测试（断开外部目标后运行）：
  ```sh
  python3 firmware/tests/pico1_usb_smoke.py
  python3 firmware/tests/pico1_usb_smoke.py --oscan1 --wch-unconnected
  ```
