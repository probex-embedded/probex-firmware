# CH32V30x 探针移植与实测记录（CH32V317 / WCH-LinkE）

[English](README.md)

本端口（`PROBEX_PORT=ch32v30x`）支持 **CH32V317**（默认板型 `ch32v317`，`profile` ID `19`，配自研 8 KiB LZ4 HC SRAM IAP 引导程序）和 **WCH-LinkE**（板型 `wchlinke`，CH32V305FBP6，`profile` ID `20`，保留原厂 8 KiB IAP 引导程序，详见文末 [WCH-LinkE 章节](#wch-linke-ch32v305)）。

本次 CH32V317 8 KiB LZ4 HC SRAM 引导版实板验证基于提交 `671669e`（早期分段 Flash 实测基于 `6549c37`），仓库版本 0.7.1、WCH GCC 15.2。提交 `18e20dd` 将 Bootloader 与应用拆分为独立 CMake 工程，外部依赖切换为 `openwch/ch32v307`（`8b3699d9`）与主线 `cherry-embedded/CherryUSB` `v1.6.1`（`c9625ffa`，最后包含 `port/ch32/ch32hs/usb_dc_usbhs.c` 的主线版本），并在 `sdk.cmake` 中对生成的 `usb_dc_usbhs.c` 副本打补丁，将 `INT_FG` 清除延迟到各中断分支末尾。以下命令在 `firmware` 目录运行。需要 CMake、Ninja、Python 3、pyelftools、pyusb、libusb 和 pyserial。8 KiB 版还需要主机端 `liblz4` 动态库（macOS 可用 `brew install lz4`，非标准路径可设置 `-DCH32_HOST_LZ4=/path/to/liblz4.dylib`）。

```sh
export PATH="$HOME/DevTools/riscv32-wch-elf-gcc-15/bin:$PATH"
tc=$PWD/ports/ch32v30x/toolchain.cmake
# Bootloader 与可选 SRAM 安装器（独立 CMake 工程）
cmake -S ports/ch32v30x/iap -B build/ch32v317-iap -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$tc" -DPython3_EXECUTABLE="$(which python3)" \
  -DCH32V307_SDK_DIR=/path/to/openwch-ch32v307 \
  -DPROBEX_CHERRYUSB_DIR=/path/to/CherryUSB
cmake --build build/ch32v317-iap --target iap install_iap
# ProbeX 应用（独立 CMake 工程）
cmake -S . -B build/ch32v317 -G Ninja -DPROBEX_PORT=ch32v30x \
  -DCMAKE_TOOLCHAIN_FILE="$tc" -DPython3_EXECUTABLE="$(which python3)" \
  -DCH32V307_SDK_DIR=/path/to/openwch-ch32v307 \
  -DPROBEX_CHERRYUSB_DIR=/path/to/CherryUSB
cmake --build build/ch32v317 --target probex
sh tests/ch32_iap/run.sh
```

CI（`.github/workflows/firmware.yml` 的 `ch32v30x` 任务）使用固定依赖构建 `ch32v317-iap`、`ch32v317` 和 `wchlinke`，运行 `tests/ch32_iap/run.sh` 并校验两份 `probex.json`，分别打包输出 `ProbeX-CH32V317.zip`（含 `probex.{bin,json,hex}`、`iap.{elf,hex}`、`install_iap.elf`、中英文 README、许可证与 `SHA256SUMS`）与 `ProbeX-WCH-LinkE.zip`（含 `probex.{bin,json,hex}`、中英文 README、许可证与 `SHA256SUMS`）。

## 应用实测（CH32V317 + CH32L103）

此前实测中，应用在启动时校验 RCC 的 144 MHz HCLK，USB 协商为 HS，Vendor 和 CDC 的四个 Bulk 端点均为 512 B。IAP 保持全速，重建的 8 KiB BL 镜像与优化前逐字节一致。

RVSWD 支持 100 / 500 kHz 和 1 / 2 / 3 / 4 / 6 / 8 / 10 MHz 档。短帧只在四处换向，3 MHz 起用定周期汇编收发数据，换向和 ACK 单独计时。10 MHz 是名义档位，32 位接收段的 SysTick 计数约 477 周期（含测量开销，约 9.7 MHz），未用示波器测引脚。CH32_WIRE_TIMING 记录普通位的 edges 和高速数据段的 payload_cycles。仅对已识别的 L103 在普通应答、2 MHz 及以上档位启用每组最多 32 B 的 SRAM 状态检查，仍逐帧检查 ACK。

| L103 HCLK | 通过的最高档 | SRAM 长度 | 读 / 写中位数 kB/s |
|---:|---:|---:|---:|
| 96 MHz | 10 MHz | 12000 B | 147.18 / 151.61 |
| 48 MHz | 10 MHz | 2000 B | 147.08 / 151.12 |
| 24 MHz | 8 MHz | 2000 B | 143.93 / 148.65 |
| 12 MHz | 4 MHz | 2000 B | 113.56 / 116.42 |

目标为 HSI × 12，改变 AHB 分频，并读回 RCC 与 EXTEN。运行时检查 ID 和 DMSTATUS，停核后通过 USB 同步请求分块读写随机数据，每组 20 轮，最后恢复 scratch。24 MHz 目标在 10 MHz 档失败，12 MHz 目标在 6 MHz 及以上出错。其他芯片或复位后未知主频请从低档开始。96 MHz 目标上同为 256 B 请求，旧版 500 kHz 为 11.41 / 11.19 kB/s，新版 10 MHz 档为 71.00 / 71.63 kB/s。

USART2 支持 1200 至 4000000 bps，DMA1 通道 6 循环接收、通道 7 分段发送，各有 8 KiB 缓冲。460800 bps 起，若有待发数据，调试帧会短暂暂停 TX 请求，RX DMA 持续运行。10 MHz 档并发发送 4 Mbaud 8N1 随机数据，2 MiB 回环为 381.45 kB/s，同时读取 3475 对 ID 和状态，无数据差异、丢字节或串口与 DMA 错误。USB OUT 背压计数允许增长。

测试靶机 v2 工程为独立的 ch32l103-probex。用 V317 的 10 MHz 档将 2480 B 镜像写入 L103 的 10 个 256 B 页，逐页查空、写入比对、主机整页回读并软件复位验证。运行 smoke 时传入与该 v2 固件匹配的 ELF。仓库内早期的 v1 测试工程已移除，靶机固件统一在外部 `ch32l103-probex` 工程构建。下文旧版本数据保留作历史记录。

## 接线与身份

- 上游 WCH-LinkE RV 2.11，8.3.4，1a86:8010，86D78F060BB3。RVSWD 接 V317 PA13/PA14，串口 RX 接 PA9。USART1 仅启用 TX（PA9）发送启动日志，115200 8N1，未初始化 PA10 RX。
- V317 芯片 ID 0x3173b568，8.3.1，应用 34b7:8003，PX317-DD7BC557，profile 19，CDC 位于 `/dev/cu.usbmodemPX317_DD7BC5572`。IAP 34b7:8317，PX317-IAP-134443008。使用实验 USB 标识，量产前须确认分配。换 USB 插口后重新核对路径。
- PC0/PC2 分别接 L103 PA13/PA14。V317 USART2 PA2/PA3 分别接 L103 PA10/PA9。三板共地，独立供电，未接目标复位。L103 USB 只供电。L103 固件由外部工程 `/Volumes/aigo_1t/DevPkgs/wch/demo/ch32l103-probex` 构建烧录（ELF 为其中的 `build/l103.elf`），先确认允许覆盖目标。现场已解除读保护并擦除原程序；测试符号（签名、版本、计数器与 scratch）由 smoke 按所传 ELF 动态定位。

## 布局与首装

应用启动时探测 8 MHz HSE。若 HSE 就绪，USB 2.0 优先协商 HS，可回退到 FS。若等待超时，系统 PLL 和 USB PHY PLL 均改用 8 MHz HSI，应用仅启用 FS。Vendor 和 CDC 的 Bulk 端点最大包长为 HS 512 B、FS 64 B。应用运行频率为 144 MHz。IAP 的系统 PLL 和 USB PHY PLL 始终使用 8 MHz HSI，运行频率为 96 MHz，且仅启用 FS。DMA 缓冲区按 4 字节对齐。

按 CH32FV2x_V3xRM 的 OBR[9:7]，实测 0x03fffd7c，模式 010，CODE 224 KiB，SRAM 96 KiB。工具显示的 288 KiB 不作为可执行区上限。配置不符时停机，没有选项字节写入路径。

引导程序固定占用前 8 KiB（`[0x08000000, 0x08002000)`），应用独占中间 212 KiB（`[0x08002000, 0x08037000)`），末页 4 KiB（`0x08037000`）存放启动记录。

8 KiB 版本的 `iap.elf` 从零地址别名启动，物理加载地址为 0x08000000。主机用 `scripts/ch32_lz4.py` 调用 `liblz4`（LZ4 HC 等级 12）将 8288 B 镜像压为单个裸块。无栈 C 入口直接解压至 0x20000000，使用已输出数据回拷，无需另分配字典。通过 SDK 屏蔽 USBHS 中断并执行 `fence.i`，再进入 `iap_ram.elf` 的 D8C 启动入口。向量、代码、常量和数据均在 SRAM，USB EP0 启用 `CONFIG_USBDEV_EP0_INDATA_NO_COPY` 直接使用对齐的描述符。构建后 `scripts/check_ch32_layout.py` 自动反汇编检查 `.reset` 段不含 `sp`/`gp`/`tp`/`ra` 且包含 `fence.i`，并对 LZ4 载荷做往返解压校验，同时生成 `generated/iap_pages.inc` 与 `probex.json` 清单。调试 BL 主体使用 `iap_ram.elf` 的符号。应用交接仍在机器模式下完成。

| 区域 | 物理起点 | 占用 / 预算（B） | 余量（B） |
|---|---|---:|---:|
| BL 解压入口、LZ4 HC 载荷 | 0x08000000 | 264 + 7126 / 8192 | 802 |
| 应用含对齐、data 加载段 | 0x08002000 | 127040 / 217088 | 90048 |
| 启动记录独占页 | 0x08037000 | 20 / 4096 | 4076 |
| BL SRAM 启动及向量、代码及常量、data、BSS、最小栈 | 0x20000000 | 480 + 7764 + 44 + 5232 + 4096 / 32768 | 15152 |
| 应用 SRAM 含最小栈 | 0x20000000 | 140 + 43396 + 12288 / 98304 | 42480 |

LZ4 HC 版实板验证了前两页 Flash 回读、在 0x20000000 硬件断点处完整回读并比对 8288 B 解压镜像、两次完整 OTA 和一次未写入退出。下文其他历史测试针对旧分段版本。

栈为链接保留值，未测最深中断嵌套。首装会将记录标为更新中，按 iap.elf 的物理页逆序写入并比较，最后写复位入口。安装器的单个 RWX 段全部位于 SRAM。仅在确认上游 LinkE 接 V317 时使用。

```sh
D=$PWD/build/ch32v317-iap
addr=$(riscv32-wch-elf-nm "$D/install_iap.elf" | awk '$3=="install_status"{print $1}')
cd "$HOME/DevTools/OpenOCD-wch/bin"
test -n "$addr" && ./openocd -f wch-riscv.cfg -c "init; halt; reset halt; load_image $D/install_iap.elf; verify_image $D/install_iap.elf; resume 0x20000000; sleep 2500; halt; dump_image $D/status.bin 0x$addr 4; reset halt; resume; shutdown"
xxd "$D/status.bin"
cd -
```

成功状态为 `17 03 00 00`。此时 USB 枚举为 IAP。若应用无法发命令，可用 LinkE 在 BL 的 `__wrap_SystemInit` 设置硬件断点，启动清零 BSS 后将 `force_iap` 写为 0x3171a9，再移除断点继续。没有假定板上有强制按键。

## OTA 与验收

```sh
python3 scripts/ch32_iap.py --path 8.3.1 --image build/ch32v317/probex.bin
python3 tests/ch32v317_smoke.py --path 8.3.1 /Volumes/aigo_1t/DevPkgs/wch/demo/ch32l103-probex/build/l103.elf
# 破坏性恢复测试会写满应用区，最后从指定镜像恢复
python3 tests/ch32v317_recovery.py --path 8.3.1 --image build/ch32v317/probex.bin
```

冒烟测试需传入与 L103 当前固件匹配的 ELF。脚本在写入测试用 SRAM 前会比对 ELF 可执行段与靶机 Flash。可加 `--expect-speed hs` 或 `--expect-speed fs` 指定预期 USB 速率。

保留同目录的 probex.json。主机核对身份、版本、分区及 SHA-256，BL 校验 Flash 与传输内容并提交 CRC32。无签名认证，只使用可信构建。沿用 [LinkE IAP 分包](https://github.com/ch32-riscv-ug/wch-protocols/blob/main/protocols/pc-to-link.ja.md#iap-frame)，只访问 V317。仅在请求进入且尚未开始写入时可用 `--exit` 代替 `--image ...`，主机先用 V317 私有控制请求 0xc0/0x31 查询。失败后重新从头发送。

- 0.7.1 → IAP → 测试版 0.7.2 → 重新首装及恢复 0.7.1。延迟 500 ms 读应答、只进不写、非法目的地、短帧、乱序、重复、错数据、提前结束、写满及超限均实测。流占用由主机 C 测试覆盖。0/4/8 KiB 扩展的分区和中断写入用模拟 Flash 回放，未做物理断电。原生 macOS 运行 portability 时需适配 Bash、Mach-O 和 timeout，本机适配后通过，跳过 ARM ELF。
- RVSWD 按[线序参考](https://github.com/ch32-riscv-ug/wch-protocols/blob/main/protocols/link-to-target.ja.md#rvswd-signals)调试。CH32_WIRE_TIMING 开启后以 SysTick 记录 53 个周期的 GPIO 操作，100/500 kHz 实测约 100004/499550 Hz，低高相位中位值分别为 479/481、86/118 个时钟。未用示波器测引脚。并发时偶有 BUSY 或帧错误，仅对 ID 和 DMSTATUS 最多额外读两次，写操作和可能触发 autoexec 的读操作均不重试。
- L103 ID 0x10310710，CPBR 0，运行 DMSTATUS 0x30c82。共享内核已为 CH32L103 登记 20 KiB SRAM 批量读写上限，并在其恢复时不置位 `resumeack`（`0x382` → `0xc82`）时兼容以运行态判定恢复。运行时只读 DMI，停核后读签名、计数器并保存、测试、恢复 SRAM。两档各重连两次，每轮 CDC 115200 8N1 并发回环 8192 B，无丢失或错序。覆盖 Vendor OUT 64/128/129/2048 B 与 IN 64 B 的 ZLP。
- **CH585 台架验证**。应用配置加 `-DCH32_TEST_SDI=ON` 后可选 100/500 kHz、1/2/8 MHz 参考档，默认关闭。CH585 使用 HSI + PLL 62.4 MHz，PC0 接 PB14，PC2 接 PB15，双方共地。SDI 期间 PC2 为浮空输入。8 MHz 是脉宽参考频率。
- **实测范围**。SDI 8 MHz 参考档和切换后的 RVSWD 500 kHz 均逐字节比对了 2664 B Demo 镜像，完成 12 KiB SRAM 随机写读、恢复和复核，并确认恢复运行后计数递增。SDK 软件复位后 RVSWD 复测通过。未验证修复后的冷启动、反向切换或串口并发。
- **CH585 RVSWD 全档位测速**（2027-01-01，62.4 MHz HSI PLL，HS Bulk MPS `512 B`；每档含运行态 64 对 `CPBR + DMSTATUS` 读取、停核校验 `2664 B` Flash 镜像、SRAM `scratch` 随机读写恢复 `256 B`/`12000 B` 各 8 轮中位数及 Flash 读 8 轮中位数，全部通过）：

| RVSWD 档位 | 256 B SRAM 读 / 写 (kB/s) | 12000 B SRAM 读 / 写 (kB/s) | 2664 B Flash 读 (kB/s) |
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

  注：已移除 `ports/ch32v30x/wch.c` 中 `probex_wch_rvswd_can_batch()` 的 `l103` 特判（改为 `!narrow && tick <= 72`）。重刷复测 CH585 `1 MHz`–`10 MHz` 均通过，`10 MHz` `12000 B` 吞吐几乎不变（`97.10 / 99.41 kB/s`，`256 B`：`81.59 / 82.83 kB/s`，Flash 读：`95.97 kB/s`），因为 CH585 的 `DMI[0x7F]` 读回 `0x00000000`，`wch_sram_kib(0)` 返回 `0`，`rd_try_wch_pair_memory()` 在进入 `DATA0/DATA1` 双字流之前就已提前退出。`bench.py` 复测 `500 kHz` 和 `10 MHz` 均通过。
- **L103**。CH32L103DS0 §1.4.26 标明双线调试，参见 [WCH-Link 使用说明](https://img.wch.cn/uploads/file/20250122/1737510981191225.pdf#page=3)。单线 100/500 kHz 和 1/2 MHz 均未获有效响应。默认固件仅公布 RVSWD。
- 最终实板在第 69 个 60 B 数据包后经 LinkE 复位。两段 BL 整页与首装回读一致，IAP 拒绝单发结束帧。从零重刷成功，复测四轮分别完成 419、398、1079、1087 对 ID/DMSTATUS 并发读取。测试仅使用复位，未隔离三路供电验证冷启动。

## WCH-LinkE (CH32V305)

`PROBEX_PORT=ch32v30x -DPROBEX_BOARD=wchlinke`（独立板型目录 `boards/wchlinke/`，`profile` ID `20`，产品名 `ProbeX WCH-LinkE`，序列号前缀 `PXWLE-`）在保留 **WCH-LinkE 原厂 8 KiB IAP Bootloader（`4348:55e0`）** 的前提下运行 ProbeX，免拆机直刷并可随时刷回原厂固件。

### 构建与烧写

```sh
export PATH="$HOME/DevTools/riscv32-wch-elf-gcc-15/bin:$PATH"
tc=$PWD/ports/ch32v30x/toolchain.cmake
cmake -S . -B build/wchlinke -G Ninja -DPROBEX_PORT=ch32v30x -DPROBEX_BOARD=wchlinke \
  -DCMAKE_TOOLCHAIN_FILE="$tc" -DPython3_EXECUTABLE="$(which python3)" \
  -DCH32V307_SDK_DIR=/path/to/openwch-ch32v307 \
  -DPROBEX_CHERRYUSB_DIR=/path/to/CherryUSB
cmake --build build/wchlinke --target probex

# 首次从原厂 RV (1a86:8010) / 出厂 IAP (4348:55e0) 刷写，或从运行中的 ProbeX WCH-LinkE 升级：
python3 scripts/ch32_iap.py --path <bus.port...> --image build/wchlinke/probex.bin
```

### 硬件映射与内存约束

- **引脚映射**：目标 RVSWD 使用 `PA13`（SWDIO）/ `PA14`（SWCLK），启动时通过 `GPIO_Remap_SWJ_Disable` 释放；CDC ACM 桥接使用 `USART3`（`PB10` TX / `PB11` RX，DMA1 通道 2 发 / 通道 3 收，无独立启动日志串口）。
- **时钟与 USB**：与 V317 共用 8 MHz HSE 探测逻辑；WCH-LinkE 无外部晶振时自动回退至 8 MHz HSI × 18 跑 144 MHz，USBHS 协商为 Full-Speed（64 B Bulk 包）。
- **兼容原厂 BL**：向量表位于 `0x08002038`（在 `+0x50/+0x54` 放置原厂校验魔数 `0x12345678` / `0x39373533`），入口从零地址别名 `0x00002000` 切至 `0x0800xxxx` 并清理 BL 残留 PFIC 中断；`Control 0x0A`（`destination=3`）在将 HCLK 临时 2 分频（`72 MHz` → Flash 访问时钟 `36 MHz ≤ 60 MHz`）后对 `0x08037F00` 执行 256 B 快闪 RMW，仅改 `0x08037F0D = 0xA5` 并软复位回 `4348:55e0`（按住板上 ModeS / `PC7` 重新插拔亦可硬件强制进 IAP）。
- **Flash 与 SRAM 预算**：CH32V305FBP6 实测 128 KiB 零等待 Flash（应用占 120 KiB：`0x08002000..0x0801FFFF`）与 32 KiB SRAM。为避免 144 MHz 下读取非零等待扩展 Flash 超过 60 MHz 访问时钟上限，应用除 `wch.c`（保持 `-O2 -mno-save-restore`）外采用 `-Oz -msave-restore`，整包链接断言严格位于 120 KiB 零等待区内（实测 `121,871 B`）；CDC 环缓缩至 `2 KiB + 2 KiB`、Vendor RX 队列 `4 × 512 B`、TX 槽 `2` 个，静态 SRAM 为 `25,192 B`（24.60 KiB），预留 `7,576 B`（7.40 KiB）栈空间。

### 实板验收（WCH-LinkE FS → CH32V317 @ 144 MHz）

在 WCH-LinkE（`CH32V305FBP6`，`0x30520518`，`PXWLE-CF34B15E`，USB 路径 `8.3.4`，FS 64 B Bulk）上完成：原厂 IAP 首刷、`Control 0x0A` 软进出厂 IAP 往返重刷、非法目的地与 Vendor 边界帧拒绝、USART3 RX 捕获 V317 启动日志、10 MHz RVSWD 并发 2 Mbaud 16 KiB TX 环缓回绕（零丢包/零错误），以及全部 9 档 RVSWD 读写校验：

| RVSWD 档位 | 256 B SRAM 读 / 写 (kB/s) | 4096 B SRAM 读 / 写 (kB/s) | 2048 B Flash 读 (kB/s) |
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
