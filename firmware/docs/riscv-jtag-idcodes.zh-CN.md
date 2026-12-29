# RISC-V 四线 JTAG 探链仿真

[主机端回归测试](../tests/riscv_dtm_chain_test.c) 使用 38 个不同的 CPU TAP IDCODE 样本，另有 15 个 PolarFire 访问入口样本。来源包括厂商文档、OpenOCD 配置、开发板日志和软核仿真。按完整 32 位 IDCODE 去重，多个产品可能共用一个值。这个样本集无法推算全行业的芯片数或厂商数。固件探链不查此表。

## 仿真范围

- 每个 CPU 样本采用表中的 IR 宽度，分别模拟单 TAP、DTM 靠 TDO、DTM 居中、DTM 靠 TDI。遍历 IDCODE 最高 4 位的全部 16 种版本值，合计 2,432 组，包含原始 ID 的 152 组。每组都验证探测、DMI 收发、在位复核、硬复位和重新发现。
- 另跑 53,040 组参数组合。TAP 数为 1–16，总 IR 从每种链的最短合法值到 64 位，DMI 地址宽度从 7 到 32 位。多 TAP 链分别测试首端、末端和轮换位置，包含复位时没有 IDCODE 的 TAP。最长 DMI 扫描为 81 位。
- [GD32VF103](https://raw.githubusercontent.com/openocd-org/openocd/master/tcl/target/gigadevice/gd32vf103.cfg) 与 [GD32VW553](https://kb.segger.com/GigaDevice_GD32VW5_Option_Bytes_Programming) 的复现用例均带上 `0x790007a3` 边界扫描 TAP。[HPM5300](https://raw.githubusercontent.com/hpmicro/hpm_sdk/master/boards/openocd/soc/hpm5300.cfg) 使用与 GD32VF103 相同的 DTM ID，另测单 TAP。[PULPissimo](https://github.com/pulp-platform/pulpissimo/issues/260) 的复现用例将 `0x10102001` 放在 DTM 与 TDO 之间。
- 以 N300/N900、ESP32-C5、ESP32-P4、ESP32-S31 和 JH7110 的 ID 对模拟双 DTM。验证自动模式返回冲突，并能分别选中 TAP 0 和 TAP 1。另测 Capture-IR 有额外 `01`、错误布局、断线、错误版本、错误 DMI 宽度及换链。手动选择格式见[协议第 6.2 节](ProbeX-Protocol.zh-CN.md)。
- 对同 ID、IR 分别为 5、8 位、DMI 地址分别为 7、32 位的两个 DTM，穷举 Capture-IR 中全部 512 种未规定位组合。每组都验证自动模式拒绝代选、手动核对布局以及逐个选择后的 DMI 传输。另测两轮回显不一致、私有长 DR 内容恰好匹配一个标记、初次读取及复位后的地址位数跳变、同 ID 与 IR 换链但 DMI 宽度变化。遇到这些不一致时必须拒绝连接并清除旧状态。
- 仿真仅借用公开的 ID 和链参数。模型按[标准 JTAG DTM](https://docs.riscv.org/reference/debug/v1.0/dtm.html) 实现版本 1 的 DTMCS 和 DMI。芯片实际支持的调试版本、厂商私有路由、FPGA 隧道、时序、访问权限和上板兼容性均需单独验证。WCH SDI、RVSWD 和 SWD 的目标标识不计入 JTAG 样本。

## CPU TAP 样本及原始出处

IR 列为测试采用的位数。仅提供识别日志的来源按标准最小值 5 位建模。Microchip 的 8 位 IR 来自 [OpenOCD MPFS 配置](https://github.com/openocd-org/openocd/blob/master/tcl/target/microchip/mpfs.cfg)。MiV1 与 HiFive1 共用一个样本，见 [Microchip 配置补丁](https://sourceforge.net/p/openocd/mailman/message/59188934/)。

| 平台或配置 | IDCODE | IR 位数 |
|---|---|---:|
| [GD32VF103 / HPM5300](https://raw.githubusercontent.com/openocd-org/openocd/master/tcl/target/gigadevice/gd32vf103.cfg) | `0x1000563d` | 5 |
| [GD32VW553](https://kb.segger.com/GigaDevice_GD32VW5_Option_Bytes_Programming) | `0x10307a6d` | 5 |
| [Nuclei HummingBird E203](https://doc.nucleisys.com/hbird_sdk/quickstart.html) | `0x1e200a6d` | 5 |
| [Nuclei N300](https://doc.nucleisys.com/nuclei_tools/openocd/intro.html#jtag-link-configuration) | `0x10300a6d` | 5 |
| [Nuclei N900](https://doc.nucleisys.com/nuclei_tools/openocd/intro.html#jtag-link-configuration) | `0x10900a6d` | 5 |
| [ESP32-C2](https://docs.espressif.com/projects/esp-idf/en/stable/esp32c2/api-guides/jtag-debugging/index.html) | `0x0000cc25` | 5 |
| [ESP32-C3](https://raw.githubusercontent.com/espressif/openocd-esp32/master/tcl/target/esp32c3.cfg) | `0x00005c25` | 5 |
| [ESP32-C5](https://docs.espressif.com/projects/esp-idf/en/latest/esp32c5/api-guides/jtag-debugging/index.html) | `0x00017c25` | 5 |
| [ESP32-C6](https://docs.espressif.com/projects/esp-idf/en/stable/esp32c6/api-guides/jtag-debugging/index.html) | `0x0000dc25` | 5 |
| [ESP32-C61](https://docs.espressif.com/projects/esp-idf/en/stable/esp32c61/api-guides/jtag-debugging/index.html) | `0x00014c25` | 5 |
| [ESP32-H2](https://docs.espressif.com/projects/esp-idf/en/stable/esp32h2/api-guides/jtag-debugging/index.html) | `0x00010c25` | 5 |
| [ESP32-H21](https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32h21/api-guides/jtag-debugging/index.html) | `0x00019c25` | 5 |
| [ESP32-H4](https://docs.espressif.com/projects/esp-idf/en/stable/esp32h4/api-guides/jtag-debugging/index.html) | `0x0001cc25` | 5 |
| [ESP32-P4](https://raw.githubusercontent.com/espressif/openocd-esp32/master/tcl/target/esp32p4.cfg) | `0x00012c25` | 5 |
| [ESP32-S31 LP](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s31/api-guides/jtag-debugging/index.html) | `0x00003c25` | 5 |
| [ESP32-S31 HP](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s31/api-guides/jtag-debugging/index.html) | `0x00020c25` | 5 |
| [Microchip MPFS025 / PIC64GX1000](https://sourceforge.net/p/openocd/mailman/message/59188934/) | `0x0f8531cf` | 8 |
| [Microchip MPFS095](https://sourceforge.net/p/openocd/mailman/message/59188934/) | `0x0f8181cf` | 8 |
| [Microchip MPFS160](https://sourceforge.net/p/openocd/mailman/message/59188934/) | `0x0f8191cf` | 8 |
| [Microchip MPFS250](https://sourceforge.net/p/openocd/mailman/message/59188934/) | `0x0f81a1cf` | 8 |
| [Microchip MPFS460](https://sourceforge.net/p/openocd/mailman/message/59188934/) | `0x0f81b1cf` | 8 |
| [Microchip RTPFS160](https://sourceforge.net/p/openocd/mailman/message/59188934/) | `0x0f8991cf` | 8 |
| [Microchip RTPFS460](https://sourceforge.net/p/openocd/mailman/message/59188934/) | `0x0f89b1cf` | 8 |
| [Microchip MiV2](https://sourceforge.net/p/openocd/mailman/message/59188934/) | `0x1c0011cf` | 5 |
| [Microchip MiV3](https://sourceforge.net/p/openocd/mailman/message/59188934/) | `0x1e50105f` | 5 |
| [SpacemiT X60](https://sourceforge.net/p/openocd/mailman/message/59350503/) | `0x10000e21` | 5 |
| [SpacemiT RCPU](https://sourceforge.net/p/openocd/mailman/message/59350503/) | `0x10308a6d` | 5 |
| [SiFive HiFive1 / Microchip MiV1](https://sourceforge.net/p/openocd/mailman/message/59386065/) | `0x10e31913` | 5 |
| [SiFive HiFive1 Rev B](https://sourceforge.net/p/openocd/mailman/message/59386065/) | `0x20000913` | 5 |
| [SiFive E31 / E51 Arty](https://sourceforge.net/p/openocd/mailman/message/59386065/) | `0x20000001` | 5 |
| [Bouffalo Lab BL616](https://sourceforge.net/p/openocd/mailman/message/59386065/) | `0x10000b6f` | 5 |
| [Bouffalo Lab BL602](https://sourceforge.net/p/openocd/mailman/openocd-devel/thread/20241103135830.F16BBD6%40openocd.org/) | `0x20000c05` | 5 |
| [Bouffalo Lab BL702 / BL702L](https://sourceforge.net/p/openocd/mailman/openocd-devel/thread/20240720150746.B7912DD%40openocd.org/) | `0x20000e05` | 5 |
| [Kendryte K210](https://github.com/kendryte/openocd-kendryte/issues/8) | `0x04e4796b` | 5 |
| [StarFive JH7110](https://forum.rvspace.org/t/openocd-config-for-visionfive-2/1452) | `0x07110cfd` | 5 |
| [NEORV32](https://stnolting.github.io/neorv32/ug/) | `0x00000001` | 5 |
| [Cadence SweRV](https://sourceforge.net/p/openocd/mailman/message/37238556/) | `0x1000008b` | 5 |
| [PULPissimo / Ibex](https://sourceforge.net/p/openocd/mailman/message/37238556/) | `0x249511c3` | 5 |

## 额外的访问入口样本

[PolarFire Icicle 的 OpenOCD 配置](https://gist.github.com/xypron/43b58aac1232e73b8eff749fbcc3b4b3) 列出系统控制、调试与跟踪等入口。去除与上表重复的值后，以下 15 个 ID 在仿真中各自充当没有 DMI 的 8 位 IR 伴随 TAP，分别放在有效 DTM 两侧，共 30 组。该安排只检验探测时能否排除其他 TAP，不能据此判断实际器件的入口功能或物理顺序。

| 系列 | 额外 IDCODE |
|---|---|
| MPFS025 | `0x0f8581cf`、`0x0f8781cf`、`0x0f8771cf` |
| MPFS095 | `0x0f8381cf`、`0x0f83c1cf` |
| MPFS160 | `0x0f8391cf`、`0x0f83d1cf` |
| MPFS250 | `0x0f83a1cf`、`0x0f83e1cf` |
| MPFS460 | `0x0f83b1cf`、`0x0f83f1cf` |
| RTPFS160 | `0x0f8b91cf`、`0x0f8bd1cf` |
| RTPFS460 | `0x0f8bb1cf`、`0x0f8bf1cf` |

## 单独运行

从仓库根目录运行以下命令。断言失败时进程会返回非零状态。

```bash
cd firmware
gcc -std=c11 -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -I{src,src/core,src/pal,src/jtag,src/protocol,src/protocol/riscv,src/target,src/target/riscv,src/usb,boards,ports/template} \
    tests/riscv_dtm_chain_test.c src/target/riscv/riscv_dtm.c src/core/probex_memory.c \
    -o /tmp/riscv_dtm_chain_test && /tmp/riscv_dtm_chain_test
```
