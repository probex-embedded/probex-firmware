# CH32V317 探针与 IAP 实测记录

[English](README.md)

本次 8 KiB LZ4 HC SRAM 引导版基于提交 `671669e`（早期分段 Flash 实测基于 `6549c37`），仓库版本 0.7.1、WCH GCC 15.2、CherryUSB `570d2b5f`。以下命令在 `firmware` 目录运行。需要 CMake、Ninja、Python 3、pyelftools、pyusb、libusb 和 pyserial。8 KiB 版还需要主机端 `liblz4` 动态库（macOS 可用 `brew install lz4`，非标准路径可设置 `-DCH32_HOST_LZ4=/path/to/liblz4.dylib`）。

```sh
export PATH="$HOME/DevTools/riscv32-wch-elf-gcc-15/bin:$PATH"
tc=$PWD/ports/ch32v30x/toolchain.cmake
cmake -S . -B build/ch32v317 -G Ninja -DPROBEX_PORT=ch32v30x -DCH32_BL_EXTRA_KIB=0 \
  -DCMAKE_TOOLCHAIN_FILE="$tc" -DPython3_EXECUTABLE="$(which python3)" \
  -DWCH_EXAM=/Volumes/aigo_1t/DevPkgs/wch/CH32V307EVT/EVT/EXAM \
  -DPROBEX_CHERRYUSB_DIR=/Volumes/aigo_1t/Github/CherryDAP/CherryUSB
cmake --build build/ch32v317 --target probex install_iap
cmake -S tests/ch32l103 -B build/ch32l103 -G Ninja -DCMAKE_TOOLCHAIN_FILE="$tc" \
  -DL103_EXAM=/Volumes/aigo_1t/DevPkgs/wch/CH32L103EVT/EVT/EXAM
cmake --build build/ch32l103
sh tests/ch32_iap/run.sh
```

## 接线与身份

- 上游 WCH-LinkE RV 2.11，8.3.4，1a86:8010，86D78F060BB3。RVSWD 接 V317 PA13/PA14，串口 RX 接 PA9，TX 接 PA10。USART1 仅发启动日志，115200 8N1。
- V317 芯片 ID 0x3173b568，8.3.1，应用 34b7:8003，PX317-DD7BC557，profile 19，CDC 位于 `/dev/cu.usbmodemPX317_DD7BC5572`。IAP 34b7:8317，PX317-IAP-134438912。使用实验 USB 标识，量产前须确认分配。换 USB 插口后重新核对路径。
- PC0/PC2 分别接 L103 PA13/PA14。V317 USART2 PA2/PA3 分别接 L103 PA10/PA9。三板共地，独立供电，未接目标复位。L103 USB 只供电。L103 单独烧录 build/ch32l103/l103.elf，先确认允许覆盖目标。现场已解除读保护并擦除原程序。测试固件 v1 的 signature 在 0xa28，version 在 0xa24，scratch 在 0x20000000 至 0x200000ff，counter 在 0x20000100。测试按 ELF 重新定位。

## 布局与首装

8 MHz HSE，系统 96 MHz，USBHS 工作在全速模式，DMA 缓冲区按 4 字节对齐。D8C 使用 SDK 原始启动文件。按 CH32FV2x_V3xRM 的 OBR[9:7]，实测 0x03fffd7c，模式 010，CODE 224 KiB，SRAM 96 KiB。工具显示的 288 KiB 不作为可执行区上限。配置不符时停机，没有选项字节写入路径。

默认 `CH32_BL_EXTRA_KIB=0`。旧构建目录可能缓存了 4，需显式指定 0。更改分区后须由 LinkE 重新首装，再用同目录的应用升级。设为 4 可构建原来的 Flash 分段版本。

8 KiB 版本的 `iap.elf` 从零地址别名启动，物理加载地址为 0x08000000。主机用 `scripts/ch32_lz4.py` 调用 `liblz4`（LZ4 HC 等级 12）将 8288 B 镜像压为单个裸块。无栈 C 入口直接解压至 0x20000000，使用已输出数据回拷，无需另分配字典。通过 SDK 屏蔽 USBHS 中断并执行 `fence.i`，再进入 `iap_ram.elf` 的 D8C 启动入口。向量、代码、常量和数据均在 SRAM，USB EP0 启用 `CONFIG_USBDEV_EP0_INDATA_NO_COPY` 直接使用对齐的描述符。构建后 `scripts/check_ch32_layout.py` 自动反汇编检查 `.reset` 段不含 `sp`/`gp`/`tp`/`ra` 且包含 `fence.i`，并对 LZ4 载荷做往返解压校验，同时生成 `generated/iap_pages.inc` 与 `probex.json` 清单。调试 BL 主体使用 `iap_ram.elf` 的符号。应用交接仍在机器模式下完成。

| 区域 | 物理起点 | 占用 / 预算（B） | 余量（B） |
|---|---|---:|---:|
| BL 解压入口、LZ4 HC 载荷 | 0x08000000 | 264 + 7126 / 8192 | 802 |
| 应用含对齐、data 加载段 | 0x08002000 | 124404 / 217088 | 92684 |
| 启动记录独占页 | 0x08037000 | 20 / 4096 | 4076 |
| BL SRAM 启动及向量、代码及常量、data、BSS、最小栈 | 0x20000000 | 480 + 7764 + 44 + 5232 + 4096 / 32768 | 15152 |
| 应用 SRAM 含最小栈 | 0x20000000 | 140 + 26612 + 12288 / 98304 | 59264 |

LZ4 HC 版实板验证了前两页 Flash 回读、在 0x20000000 硬件断点处完整回读并比对 8288 B 解压镜像、两次完整 OTA 和一次未写入退出。下文其他历史测试针对旧分段版本。

栈为链接保留值，未测最深中断嵌套。首装会将记录标为更新中，按 iap.elf 的物理页逆序写入并比较，最后写复位入口。安装器的单个 RWX 段全部位于 SRAM。仅在确认上游 LinkE 接 V317 时使用。禁止将分段 BL 展平后整片烧写。

```sh
D=$PWD/build/ch32v317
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
python3 tests/ch32v317_smoke.py --path 8.3.1 build/ch32l103/l103.elf
# 破坏性恢复测试会写满应用区，最后从指定镜像恢复
python3 tests/ch32v317_recovery.py --path 8.3.1 --image build/ch32v317/probex.bin
```

保留同目录的 probex.json。主机核对身份、版本、分区及 SHA-256，BL 校验 Flash 与传输内容并提交 CRC32。无签名认证，只使用可信构建。沿用 [LinkE IAP 分包](https://github.com/ch32-riscv-ug/wch-protocols/blob/main/protocols/pc-to-link.ja.md#iap-frame)，只访问 V317。仅在请求进入且尚未开始写入时可用 `--exit` 代替 `--image ...`，主机先用 V317 私有控制请求 0xc0/0x31 查询。失败后重新从头发送。

- 0.7.1 → IAP → 测试版 0.7.2 → 重新首装及恢复 0.7.1。延迟 500 ms 读应答、只进不写、非法目的地、短帧、乱序、重复、错数据、提前结束、写满及超限均实测。流占用由主机 C 测试覆盖。0/4/8 KiB 扩展的分区和中断写入用模拟 Flash 回放，未做物理断电。原生 macOS 运行 portability 时需适配 Bash、Mach-O 和 timeout，本机适配后通过，跳过 ARM ELF。
- RVSWD 按[线序参考](https://github.com/ch32-riscv-ug/wch-protocols/blob/main/protocols/link-to-target.ja.md#rvswd-signals)调试。CH32_WIRE_TIMING 开启后以 SysTick 记录 53 个周期的 GPIO 操作，100/500 kHz 实测约 100004/499550 Hz，低高相位中位值分别为 479/481、86/118 个时钟。未用示波器测引脚。并发时偶有 BUSY 或帧错误，仅对 ID 和 DMSTATUS 最多额外读两次，写操作和可能触发 autoexec 的读操作均不重试。
- L103 ID 0x10310710，CPBR 0，运行 DMSTATUS 0x30c82。共享内核已为 CH32L103 登记 20 KiB SRAM 批量读写上限，并在其恢复时不置位 `resumeack`（`0x382` → `0xc82`）时兼容以运行态判定恢复。运行时只读 DMI，停核后读签名、计数器并保存、测试、恢复 SRAM。两档各重连两次，每轮 CDC 115200 8N1（USART2 支持 1200–1,000,000 bps、8 位数据、1/2 停止位、无/奇/偶校验，受 DTR 控制）并发回环 8192 B，无丢失或错序。覆盖 Vendor OUT 64/128/129/2048 B 与 IN 64 B 的 ZLP。
- CH32L103DS0 §1.4.26 标明双线调试，参见 [WCH-Link 使用说明](https://img.wch.cn/uploads/file/20250122/1737510981191225.pdf#page=3)。PC2 设浮空输入，以 PC0 尝试单线 100/500 kHz、1/2 MHz 均未获有效响应。默认只公布 RVSWD。CH32_TEST_SDI 仅用于台架，单线读写、模式切换及并发测试待换支持单线的目标验证。
- 最终实板在第 69 个 60 B 数据包后经 LinkE 复位。两段 BL 整页与首装回读一致，IAP 拒绝单发结束帧。从零重刷成功，复测四轮分别完成 419、398、1079、1087 对 ID/DMSTATUS 并发读取。测试仅使用复位，未隔离三路供电验证冷启动。
