# MCU-Link Base PA6 自动更新

仅用于 Embedded Artists MCU-Link Base PA6（LPC55S69JBD64）运行的 ProbeX。更新对象是探针。启动器仅使用 CPU0、USB1 和片内 Flash，不访问 J6 目标板或 J7 串口。本版采用单应用区直接写入。启动器全程使用 100 MHz，满足 ROM IAP 擦写时钟要求。LPC55S69 1B 仅在应用中切换到 150 MHz。此前的[实测记录](../Regions-PA6.zh-CN.md)使用旧布局。

## 从旧版迁移

在虚拟 U 盘的 `INFO_UF2.TXT` 中核对 `UF2 Bootloader 2.0`。已安装 1.0 的设备需要通过 ROM ISP 重新安装本版 `pa6-factory.bin` 一次。拖放应用文件不能更新启动器。两个版本的应用记录和 UF2 扩展标签不同，启动器会拒绝另一种布局的文件。安装 2.0 后，日常更新只需进入 U 盘模式并拖入配套的 `pa6-app.uf2`。

## 首次安装

独立 GPIO 镜像没有驻留启动器。首次需通过 ROM ISP 安装一次。启用 UF2 构建产生的 `pa6-factory.bin` 包含启动器和应用，`pa6-app.uf2` 用于后续更新。仅含 UF2 的更新包无法用于首次安装。仅使用可信来源的镜像。CRC32 用于检测损坏，没有签名验证或防降级。

1. 确认已备份原固件并核验分发包 `sha256sum -c SHA256SUMS`。断开目标和 J1，短接 J3，再接 J1。参见 [NXP UM11931 §3.2](https://www.nxp.com/docs/en/user-manual/UM11931.pdf#page=4)。
2. 确认选中正确的 MCU-Link ROM ISP 设备。仅适用于允许普通未签名镜像的板卡。通过 NXP ROM ISP 工具将 `pa6-factory.bin` 写到探针地址 `0x00000000`，擦写范围为 `[0, 0x90000)`，写后回读逐字节比较。最后一页是新版应用记录，写入后不能再单独擦除。不要整片擦除或触碰 PFR、CMPA、CFPA。不要把重定位后的应用 BIN 单独写到零地址。
3. 拔掉 J1，移除 J3，再接 J1。用下面的 `verify` 核对应用。以后 J3 保持断开。初装中断或应用无法枚举时，可通过 J3 重装。

## 日常操作

下面以快速 GPIO 更新包为例，在解压目录运行。若使用本地构建，请将文件名换为对应的 `pa6-app.uf2`，脚本位于 `firmware/ports/lpc55s69/uf2/`。Linux 需要 Python 3、PyUSB、libusb、两个 USB ID 的设备访问权限。先退出持有 ProbeX 接口的调试程序。示例中的序列号要与实物一致。脚本不会刷写 ROM ISP，也不会解绑系统磁盘驱动。

```sh
serial=PXML-XXXXXXXX
image=pa6-app.uf2
python3 pa6_uf2.py check "$image"
python3 pa6_uf2.py update --serial "$serial" "$image"
python3 pa6_uf2.py verify --serial "$serial" "$image"
```

- `check` 只校验本地文件。非本布局、错板、截断、乱序或校验错误会在访问 USB 之前被脚本拒绝。
- `verify` 对应用执行 HELLO、板型检查和启动器已校验的长度与 CRC32 比对。不会重启。
- `update` 用一条命令完成回跳、发送、重启和核对。成功返回 0。脚本锁定序列号、设备名和原 USB 路径，失败时返回非零。已在 UF2 模式可直接重试。若脚本无法确认旧应用的布局，先核对 USB 连接，再按上面的迁移流程操作。
- 只进入 U 盘模式时用 `python3 pa6_uf2.py enter --serial "$serial"`。将一个对应 PA6 的 UF2 拖入 `PROBEX-UF2`。这是虚拟 FAT16 盘，写入的普通文件不保存。写完并校验通过后自动重启。如果写入中断，请重新上电并再次拖入完整文件，或重新执行 `update`。开始写应用页后，原应用无法保证保留。

## 实现与恢复边界

| 探针地址，含端点 | 内容 |
| --- | --- |
| 0x00000–0x0ffff | 驻留启动器，更新接口禁止擦写 |
| 0x10000–0x8fdff | 双核共用应用，最多 523776 B（511.5 KiB） |
| 0x8fe00–0x8ffff | 应用有效记录，最后写入 |
| 0x90000 及以上 | 更新接口禁止擦写 |

应用的控制命令 `0x0a` 携带 `02`。CPU1 释放调试传输，CPU0 只在 USB IN 完成后断开 USB、写入 NOLOAD 双字标记并复位。启动器消费并清除一次性标记。未收到完整应答时取消回跳。应用使用原型 USB ID `34b7:8003`，启动器暂用 `34b7:80a6`，序列号都来自同一 UID。量产前应分配获授权的 USB ID。

脚本用设备级 EP0 请求，wValue 为 0x5041，wIndex 为 6。启动器 OUT 0x51 重置接收进度，OUT 0x52 每次提交 512 B。应用 IN 0x53 返回 16 B 小端记录，含标识、板型、对齐后长度和 CRC32。脚本无需挂载或直接写入块设备。拖放路径使用 CherryUSB MSC，两个入口共用同一解析器。

只接受带 [LPC55 家族号](https://github.com/microsoft/uf2/blob/master/utils/uf2families.json) 和 [UF2 扩展标签](https://github.com/microsoft/uf2#extension-tags) 的 PA6 文件。每块 256 B 数据，设备类型 0x36415058，自定义标签 0x6192df 存放长度、CRC32 和 0x33465850 格式标识。主机工具检查启动器的 USB 设备版本 0x0200。每次只传一个完整文件。

工厂包要求两个 BIN 在各自向量页的 `0x1f0` 处提供四个小端 32 位字段，依次是 PA6 板号、格式标识、链接起点（启动器为 0，应用为 0x10000）和记录地址 0x8fe00。打包器拒绝混用两代文件。启动器收到第 0 块时检查栈顶与复位向量，第 1 块检查布局。乱序传输可能先写入其他页，完成和启动时仍会检查整个镜像。

接收中只允许同一个文件。中途换包请先重新连接，或用脚本重新开始。USB 总线复位会清除未完成的进度。文件收齐后的半秒内，启动器拒绝其他文件，继续提交已收齐的文件。普通文件系统写入不影响更新。无效 UF2、换包冲突和同步写入失败会返回磁盘写错误。旧版 1.0 启动器可能静默忽略新版文件。

复制结束后还要等待设备重启。若仍停在 U 盘模式，重新读取 `INFO_UF2.TXT` 查看当前状态（系统可能缓存文件）。`Verification failed` 表示应用未通过校验，`Manifest write failed` 表示提交记录失败。重新拖入完整文件，重启后用 `verify` 核对。

顺序到达的两个半页在 RAM 中拼成一个 512 B 页，直接写入应用地址并回读。缓存最多保留 64 个待配对半页。乱序碰撞时，先把收到的半页和填充值写到其目标页，另一半到达时读回、合并并重写。重复块只核对内容。首次写应用页前使旧记录失效。只有收齐全部块并校验向量表及整包 CRC 后，才写入有效记录。

复位时启动器只校验已写入的应用，不再复制镜像。断电或校验失败后，如果记录无效或内容不匹配，设备停留在 UF2 模式，等待重新传入。没有旧版回滚副本。CRC 无法识别校验正确但不能正常工作的程序，必要时通过 J3 进入 ROM ISP 恢复。

## 从源码构建和测试

在仓库根目录构建 Fast GPIO 版，deps 指向上级 README 中准备的依赖目录。

```sh
dir=firmware/build/pa6-uf2
cmake -S firmware -B "$dir" -G Ninja \
    -DPROBEX_PORT=lpc55s69 -DPROBEX_PA6_UF2=ON \
    -DCMAKE_TOOLCHAIN_FILE="$PWD/firmware/ports/lpc55s69/arm-gcc.cmake" \
    -DMCUX_SDK_DIR="$deps/mcux-sdk" -DCMSIS_DIR="$deps/CMSIS_6" \
    -DPROBEX_CHERRYUSB_DIR="$deps/CherryUSB"
cmake --build "$dir"
python3 firmware/tests/pa6_uf2_test.py "$dir"
python3 firmware/tests/mcu_link_pa6_test.py "$dir"
python3 firmware/tests/pa6_swo_test.py "$dir"
u=firmware/ports/lpc55s69/uf2
d=$(mktemp -d)
cc -std=c11 -O2 -Wall -Wextra -Werror -I"$u" "$u/update.c" "$u/fat.c" \
    firmware/tests/pa6_uf2_flash.c -o "$d/flash"
"$d/flash" "$dir/pa6-factory.bin" "$dir/pa6-app.uf2" "$d/disk.img"
fsck.fat -n "$d/disk.img"
```

构建目录中的 `pa6-app.uf2` 对应该目录选择的调试引擎，`pa6-factory.bin` 也会内置该引擎。默认不开启 UF2，独立固件仍从地址零启动。Python 离线测试依赖 Unicorn，ROM IAP、掉电、复位保留、USB PHY 和总线均由模型替代。
