## v0.6.1 · Cortex-M 调试 / Cortex-M debug

- 支持 APv2 的 SWD 探针可通过 DFP v2 声明块写能力。旧版空查询保持兼容。写入失败时，部分数据可能已生效，请勿自动重发。
- 停核后可批量设置 APv1、APv2 硬件执行断点。回执报告已安装或回滚后仍需清理的断点数，并区分 FPB 已满和访问故障。
- 等待停核时保留首次复位或锁死状态。主机收到超时回执时也应检查有效的 DHCSR。

SWD probes can advertise APv2 block writes through DFP v2. Legacy capability queries remain compatible. A failed write may have committed a prefix. Do not replay it.

On halted APv1 and APv2 cores, grouped breakpoint receipts report the installed prefix or the points retained after rollback. Hosts can distinguish FPB exhaustion from access faults. WAIT preserves the first reset or lockup observation, including valid DHCSR evidence on timeout.

## 固件选择与升级 · Firmware guide

### MCU-Link Base PA6 (LPC55S69)

仅限 Base PA6。请先在 INFO_UF2.TXT 确认启动器为 **2.0**，再拖入 `ProbeX-MCU-Link-PA6.uf2`。**1.0 不支持直接升级**，拖放可能显示成功但不会更新。首次安装和从 1.0 迁移均须通过 J3 ROM ISP 一次性安装 `ProbeX-MCU-Link-PA6.zip` 中的 `pa6-factory.bin`，请先阅读包内说明。重连后核对版本或 CRC。两种下载均附同名 `.sha256` 文件。

Base PA6 only. Verify the matching SHA-256 file before use. Use the standalone UF2 only with **loader 2.0** (see INFO_UF2.TXT). Loader 1.0 can report a successful copy without installing the file. For initial installation or migration from 1.0 via J3 ROM ISP, follow the guide in the ZIP before programming the factory image. Verify the installed version or CRC after reconnecting. Do not flash the relocated application at address zero.

[初装和升级 / Installation and updates](@SOURCE@/firmware/ports/lpc55s69/uf2/README.md)

### Raspberry Pi Pico 1 (RP2040) · USB Full Speed

下载 **`ProbeX-Pico1-RP2040.uf2`** 和 **`ProbeX-Pico1-RP2040.uf2.sha256`**。校验通过后，按住 BOOTSEL 接入 USB，松开按键，把 UF2 复制到 `RPI-RP2` 盘。仅支持 3.3 V 逻辑电平。

Verify the Pico 1 image with `sha256sum -c ProbeX-Pico1-RP2040.uf2.sha256`. Hold BOOTSEL while connecting USB, release it and copy the UF2 to the `RPI-RP2` drive. Use 3.3 V logic only.

[接线与时钟档位](@SOURCE@/firmware/ports/rp2040/README.zh-CN.md) · [Pinout and clock rates](@SOURCE@/firmware/ports/rp2040/README.md)

### Raspberry Pi Pico 2 (RP2350) · USB Full Speed

下载 **`ProbeX-Pico2-RP2350.uf2`** 和 **`ProbeX-Pico2-RP2350.uf2.sha256`**。按住 BOOTSEL 接入 USB，松开按键后把 UF2 拖到启动盘。调试 3.3 V 的 STM32 时，GP3 接 SWDIO，GP4 接 SWCLK，两块板共地。

Download the two files above and run `sha256sum -c ProbeX-Pico2-RP2350.uf2.sha256`. Hold BOOTSEL while connecting USB, release it and drag the UF2 onto the drive. For a 3.3 V STM32 board, connect GP3 to SWDIO, GP4 to SWCLK and GND to GND.

| STM32F103ZET6 · 30 MHz · 4 KiB | SRAM 读 / Read | SRAM 写 / Write |
|---|---:|---:|
| SWD | 1.069 MB/s | 0.881 MB/s |
| JTAG | 1.069 MB/s | 0.880 MB/s |

[完整接线与采样性能 / Pinout and sampling results](@SOURCE@/firmware/ports/rp2350/README.md)

### HPM53xx

下载 **`@BUNDLE@.zip`** 和同名 `.sha256` 校验文件。核对 SHA-256 后解压 ZIP。日常升级通常只需下表中的一个 UF2 文件。请按探针本身的型号选文件，HSLink Pro 和 akaLink Lite 显示为 **ProbeX Lite**，新版应用在 akaLink Pro A.0 上显示为 **ProbeX Pro**。

Download the image ZIP and its matching SHA-256 file from **Assets**. Verify the ZIP before extracting it. Choose by **probe model**, not the target MCU or USB product name. HSLink Pro and akaLink Lite appear as **ProbeX Lite**. The updated app identifies akaLink Pro A.0 as **ProbeX Pro**.

### 1. 日常升级 · UF2 update

| 探针型号 / Probe | 应用文件 / Application | 如何进入 UF2 模式 / Enter UF2 mode |
|---|---|---|
| HSLink Pro v1.0 / v1.2.1 / v1.3.1 | `images/hslink_pro.uf2` | 按住 BOOT 键上电，保留原厂 CherryUF2。Hold BOOT at power-on. **UF2 only.** |
| ProbeX OB（HPM5100EVK RevB 板载） | `images/probex_ob.uf2` | 按住探针 OTA 键（PA10）上电或复位。Hold the probe’s OTA button at power-on or reset. |
| akaLink Lite / Pro A.0 | `images/AkaLink.uf2` | 新版引导支持上电或复位时拉高 PA10（J101.1 接 J101.2），也可软件进入。With the updated loader, hold PA10 high at reset or use **Enter UF2 Bootloader**. Release PA10 once HPMBOOT appears. |
| HPM5300EVK | `images/hpm5300evk-uf2.uf2` | 复位时拉低 PA09。Hold PA09 low during reset. |
| HPM5301EVK Lite | `images/hpm5301evklite-uf2.uf2` | 复位时拉低 PA09。Hold PA09 low during reset. |

1. 确认已装对应的 UF2 引导程序。支持软件进入的设备也可使用 `enter_bootloader`，目标选 `uf2`。A matching UF2 loader is required. Supported devices can also enter it through software.
2. 等待 `HPMBOOT` 盘出现，核对 `INFO_UF2.TXT` 中的板型，再复制表中匹配的 `.uf2`。Check the board ID on the UF2 drive, then copy only the matching application.
3. 等待写入完成和自动重启，确认 ProbeX 重新连接。Wait for the probe to reboot and reconnect.

akaLink 两款共用同一份应用和引导。旧 Lite TinyUF2 可直接更新应用。原厂 Pro 请先备份整片并确认能恢复，再更换引导。引导不操作 J103.19，仅应用识别到 Pro 后开启 5 V，连接自供电目标时请隔离该脚。
Both akaLink models share one loader and application. Legacy Lite TinyUF2 accepts the new app. Before replacing the stock Pro loader, back up the entire flash and verify recovery access. Isolate J103.19 on self-powered targets. Only the Pro application enables 5 V. The loader leaves PB13 untouched.

### 2. 首次安装或恢复 · TinyUF2 installation or recovery

**已有可用的 UF2 引导程序时跳过此步骤。HSLink Pro 禁用下列所有 BIN 文件。** Skip this section for normal updates. Never use these BIN files on HSLink Pro.

| 探针型号 / Probe | 引导程序 / Bootloader |
|---|---|
| ProbeX OB | `boot/probex_ob_bootloader.bin` |
| akaLink Lite / Pro A.0 | `boot/AkaLinkBootloader.bin` |
| HPM5300EVK | `boot/hpm5300evk_bootloader.bin` |
| HPM5301EVK Lite | `boot/hpm5301evklite_bootloader.bin` |

用适配板卡的烧录工具将对应 BIN 写入**探针自身**的 XPI0 Flash 起始位置（偏移 `0x0`，映射地址 `0x80000000`）。复位后按第 1 节安装应用。没有有效应用时，TinyUF2 会自动进入升级模式。

Program the matching loader at offset zero of the **probe’s** XPI0 flash. Reset and install the UF2 application from section 1. With no valid application, TinyUF2 opens the update drive automatically.

### 3. EVK 独立启动 · Standalone XIP alternative

**此方式会覆盖 TinyUF2，不能与上面的 UF2 方式叠加。** These images replace TinyUF2. To restore drag-and-drop updates, reinstall the loader first.

| 探针型号 / Probe | 直写镜像 / XIP image |
|---|---|
| HPM5300EVK | `images/hpm5300evk-xpi0.bin` |
| HPM5301EVK Lite | `images/hpm5301evklite-xpi0.bin` |

用烧录工具从探针 XPI0 偏移 `0x0` 写入对应镜像并复位。**不要把 BIN 文件复制到 UF2 盘。** Program the matching image at XPI0 offset zero and reset. Never drag a BIN file onto the UF2 drive.

[中文接线与安装指南](@SOURCE@/firmware/README.zh-CN.md) · [Wiring and installation](@SOURCE@/firmware/README.md)
