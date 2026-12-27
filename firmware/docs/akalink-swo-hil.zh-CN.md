# akaLink Lite（profile 6）SWO 实板验收

以下命令在 `firmware/` 目录执行。仅第一节可以在没有测试板时运行。其余步骤会打开 USB 并开始新协议会话，请先退出后端、调试器和串口终端，独占空闲的测试探针。脚本不刷写、不重启，也不驱动 nRESET。JTAG 附着会切换调试接口并请求 DAP 上电。

## 1. 离线自检

在 `firmware/` 下运行完整检查。SWO 部分需要 Bash、GCC、GNU `timeout` 和 Python 3.10+，无需 PyUSB、pyserial 或测试板。

```sh
bash scripts/check_portability.sh
```

检查脚本依次运行 C 端 DMA 模型、19 项 Python 测试和 14 项 Python/C 联调。联调通过管道模拟 USB 端点，所有请求都进入固件的 `probex_protocol_engine_poll()`。HELLO、GET_FIRMWARE_INFO 和 RESET_SESSION 由 `tunnel_control.c` 处理，帧解析、会话调度、SWO 处理和 USB TX 队列使用仓库源码。

脚本从 `hpm_cdc_uart.c` 和 `probex_usb.c` 按函数名提取源码，在临时目录编译。联调按固件前台顺序在协议轮询后调用 `cdc_uart_bridge_poll()`，通过 `uart_session_reset()` 释放 SWO 并丢弃旧 RX 数据。DTR 和断连事件通过独立的管道标记注入，进入固件的 USB 回调，不占用协议命令。缺少函数或定义不唯一时构建失败。

离线环境模拟板型、时钟、UART、DMA、端点重启和 CDC 数据传输，使用测试版固件信息。没有 CherryUSB 时，脚本生成仅用于联调的声明和宏。CDC 检查覆盖前台是否恢复调度，实际串口收发和硬件中断时序仍需实板验证。

`rates` 场景先模拟旧主机跳过 RATES 直接 START，再在采集中和 STOP 后分别查询合法与非法参数，核对 STATUS 不变并逐字节检查尾包。详见[协议说明](ProbeX-Protocol.zh-CN.md)。

正常场景在首个 READ 回包传递途中触发 Ctrl+C。模拟 DMA 写入跨越环形缓冲区边界及 32 位计数回绕。STOP 时已读 4096 字节，剩余 4197 字节分两包排空，再验证空读和 RELEASE。测试逐字节核对全部 8293 字节。

以下六个反向用例必须命中指定错误，脚本还会核对完整命令顺序、已落盘的有效数据及清理结果。

| 用例 | 故障注入 | 预期结果 |
|---|---|---|
| `short-tail` | STOP 前少产生 1 字节，冻结 4196 字节 | 排空后共 8292 字节，低于测试要求的 8293 字节 |
| `lost-byte` | STOP 仍报告 4197 字节，最后一个 READ 少返回 1 字节 | 尾包计数不一致，文件保留前 8192 字节 |
| `offset` | 首个尾包偏移从 4096 改为 4097 | 拒收该包，文件保留前 4096 字节 |
| `dma` | 首个 READ 前置位 DMA 故障 | 固件上报标志 0x04，主机直接 RELEASE，不写入错误数据 |
| `release` | 排空后向 SWO 处理函数传入不匹配的释放 ID | 固件返回 INVALID_STATE，主机发送 RESET_SESSION，不报告 RELEASE 成功 |
| `dma-release` | DMA 故障后 RELEASE 也失败 | 保留原始 DMA 错误，另报释放失败，并请求会话复位 |

`release` 和 `dma-release` 会延迟一次 RESET_SESSION 的 USB 应答提交。应答排队时旧会话和 SWO 占用必须仍有效。提交后固件清空会话并请求 CDC 清理。重新握手前，GET_FIRMWARE_INFO 必须返回 INVALID_STATE。随后在同一 C 进程和管道内再次握手并采集，验证会话 nonce 和采集 ID 均已更新，且 8293 字节完整一致。

另有两项会话检查。

- `profiles` 遍历除 6 以外的 255 种板型字段值。字段为 0 时，固件按构建默认值返回 profile 1。每次只允许 HELLO 和 GET_FIRMWARE_INFO，拒绝后不得查询 CAPS、打开 CDC 或创建采样文件。
- `hello-active` 在采集期间直接发送新 HELLO，确认旧占用释放后能在同一进程完成新一轮采集。

以下四项先拉高 DTR，要求 START 返回 BUSY。拉低后启动采集，再拉高 DTR，检查 CDC 不会抢占 SWO。每项最后都在同一进程重新握手，核对新 nonce、新采集 ID 和全部 8293 字节。

| 用例 | 事件 | 恢复要求 |
|---|---|---|
| `dtr-release` | STOP 后切换 DTR，排空 101 字节尾包再 RELEASE | 保留 DTR，恢复 115200 波特率与 CDC 调度，再次 START 仍返回 BUSY，直到 DTR 拉低 |
| `dtr-reset` | 采集中发送 RESET_SESSION | 等应答提交后释放 SWO，保留 DTR，恢复 CDC，拒绝未握手的查询 |
| `disconnect-active` | READ 写入端点时模拟断连，DMA 有 37 字节未读 | 清除 DTR，忽略迟到的 DTR 请求，丢弃残留数据，主机停止发送清理命令 |
| `disconnect-frozen` | STOP 后还有 101 字节未读时断连 | 清除冻结占用，重启 RX，重连后必须重新打开 CDC |

两项断连检查均经过 USB 隔离、模拟总线复位和重新配置，重新握手前查询必须返回 INVALID_STATE。

若错误未被检出、命令顺序不符、资源未恢复或 C 进程异常退出，整轮检查失败。成功时可见 14 行 `PASS SWO Python/C`。临时程序和采样文件自动清理。

如只需运行 Python 模拟测试或查看实板参数，可执行以下命令。

```sh
python3 -B tests/akalink_swo_hil_test.py -v
python3 -B tests/akalink_swo_hil.py --help
```

仅使用 Python 标准库和模拟 USB 回包。测试覆盖所有非 6 的 profile、损坏的身份信息、手动停止、长测模拟时钟、尾包异常、偏移和错误标志、请求 tag 回绕、USB 断连及超时、信号处理、文件写入失败和 DTR 恢复。离线结果不能证明实际吞吐率或电气连接。

## 2. 设备和接线

- 主机使用 Python 3.10+、PyUSB 和 libusb。恢复测试还需要 pyserial。USB vendor 接口 0 和匹配的 CDC 端口都需可访问。脚本不会卸载驱动或重新设置 USB 配置。
- 只使用已装有待验固件的 akaLink Lite。按完整序列号选择唯一的 `34b7:8003`、产品名 `ProbeX Lite` 设备。名称和序列号前缀不足以区分 profile 1、3、6。
- J103.1 接目标 VTref，共地。J103.7 接 SWDIO/TMS，J103.9 接 SWCLK/TCK，J103.5 接 TDI。**J103.13 始终接目标 TDO/SWO，走 PA09 → UART2_RXD → DMA**。不增加 RX 线，不短接 TDI/TDO，不允许两个输出同时驱动同一根线。
- 目标端自行配置异步 NRZ SWO，波特率与脚本一致。建议预置可按键启停、切速的持续数据源，保留可复现的测试序列。脚本只接收原始字节，不配置目标 ITM/TPIU，不进行 ITM 解码。开始前保持输出空闲高，看到 `READY` 后启动数据源，采集中避免其他工具接管探针。
- 完整恢复测试还要求目标支持 SWD 与 Arm JTAG 切换，并能在同一 TDO/SWO 引脚输出已知的 8N1 字节标记。可让目标在 SWO 模式重复发固定 ITM 包，将**线上实际包头及负载**作为 CDC 标记。若目标不支持这些条件，记录未测项，不得将单独采集通过记为恢复通过。

## 3. 身份门禁和能力检查

确认测试板和序列号后，再把下例占位符换成实际值。任何实板命令均重新检查身份，不能跳过。

```sh
SN=PXLITE-XXXXXXXX
python3 -B tests/akalink_swo_hil.py --serial "$SN"
```

协议要求先发 HELLO，再发 GET_FIRMWARE_INFO。HELLO 会结束上次调试会话。返回 profile 非 6、格式错误或通信失败时立即退出，不发 CAPS、START、SWD 或 JTAG 命令，不打开 CDC，不尝试其他设备。不得拿已知 profile 1 的设备做反向测试，使用离线用例即可。

默认构建预期看到 `profile=6`、`CAPS max_baud=10000000 ring=8192` 和 `PASS`。记下探针序列号、固件版本、构建时间、目标型号、目标时钟和数据源配置。若 CAPS 不可用，结束测试。支持扩展时还应看到 `RATES NRZ min=10000 max=10000000 continuous_max=8000000 discrete=(10000000,)`。查询失败立即停止，旧固件未声明扩展时跳过此查询。

## 4. 多档波特率

依次设置目标和脚本为同一档，每档采集 30 秒。可按目标时钟能整除的波特率补充测试。默认连续范围为 10 kbaud 至 8 Mbaud，另有 10 Mbaud 离散档，根时钟 80 MHz、8 倍过采样、分频 1。兼容构建可指定 `-DPROBEX_SWO_MAX_BAUD=8000000`，其 RATES 无离散档。实际稳定速率需逐档记录。以下循环每档需要人工确认，任何失败都会停止后续档位。

```sh
for baud in 115200 500000 1000000 2000000 4000000 8000000; do
    printf '准备目标 NRZ %s，回车开始，看到 READY 后启用输出\n' "$baud"
    read -r answer || break
    python3 -B tests/akalink_swo_hil.py --serial "$SN" --baud "$baud" \
        --seconds 30 --min-bytes 16384 --max-idle 5 || break
done
```

仅当查询允许 10 Mbaud，且信号源能精确输出 10 Mbaud 时，再执行以下测试。使用可验证的递增序列，采集期间核对接收内容，记录停止后的尾包，并按后文复测 CDC 恢复。8N1 连续满载约为 1 MB/s，8192 字节空环约 8.192 ms 即可填满。检查序号连续性、错误标志和吞吐量，不能仅凭命令成功判定无丢字节。

```sh
python3 -B tests/akalink_swo_hil.py --serial "$SN" --baud 10000000 \
  --seconds 30 --min-bytes 16384 --max-idle 5 --output /tmp/akalink-10m-run01.bin
```

每档应收到至少两个环形缓冲区的数据，无超过 5 秒的主机读数空窗（含启动等待），实际波特率误差不超过 2%。若需核对内容，追加 `--output /tmp/akalink-2m-run01.bin` 等新文件名，按已知数据源核对序号及内容。脚本拒绝覆盖已有文件。散列用于标识原始采样，起止点不同的两次采样不能直接比较散列。

## 5. 长时间与计数回绕

先用稳定速率持续采集一小时。默认仅计算 SHA-256 和计数，不把流保存在内存中。每 10 秒输出累计字节及最近一次非空读取距今的时间。

```sh
python3 -B tests/akalink_swo_hil.py --serial "$SN" --baud 2000000 \
    --seconds 3600 --max-idle 5 --min-bytes 100000000
```

再用已验证的高速档实际跨过 4 GiB。下例要求平均至少约 597 kB/s，目标输出不足可延长时长。每包校验 32 位 offset 与主机累计字节数低 32 位相符，USB tag 从 65535 回到 1。

```sh
python3 -B tests/akalink_swo_hil.py --serial "$SN" --baud 8000000 \
    --seconds 7200 --max-idle 5 --min-bytes 4294967297
```

`--seconds` 是本轮主机测试时长。省略后一直读到手动停止，空包不会触发停止。定时测试提前按 Ctrl+C 仍会排空和释放，结果按时长不足处理。不要使用外部 timeout 或强杀进程。

## 6. 手动停止、尾包与恢复

下例适用于 DAP 后带一个 5 位旁路 TAP 的目标。单 TAP 使用 `--bypass-ir 0`。标记示例 `01 41 01 42` 对应连续两条端口 0 单字节 ITM 输出 A、B，须按实际线上字节调整。CDC 测试速率可用 `--cdc-baud` 调整。

```sh
python3 -B tests/akalink_swo_hil.py --serial "$SN" --baud 2000000 \
    --recover --require-tail --bypass-ir 5 --cdc-baud 115200 --marker 01410142
```

1. 仅在确认 profile 6 后，脚本按相同 VID、PID 和序列号匹配唯一 CDC。DTR 置位时 START 必须返回 BUSY。撤销 DTR 后读取基准 SWD DPIDR，再开始采集。
2. 采集中重新置位 DTR，JTAG 配置必须返回 RESOURCE_CONFLICT，SWD DPIDR 必须与基准相同。看到 READY 后开启持续输出，至少观察两次进度。
3. 数据仍在流动时按一次 **Ctrl+C**。STOP 后再尝试 JTAG 必须仍被拒绝。STATUS 的剩余量须与 STOP 一致，各次 READ 满足上次剩余量等于本包长度加当前剩余量。排空后再读一次必须为零，随后 RELEASE 并确认 CAPS 空闲。若尾包恰好为空，`--require-tail` 会判本轮未覆盖，重新运行。
4. 保持 DTR 置位，确认 START 仍返回 BUSY。按提示将目标同一引脚切到指定 CDC 标记流，按回车。脚本用 SWJ_PINS 保持双线会话，清空旧缓存，5 秒内必须收到至少两个标记。此项验证 CDC RX 和 DTR 恢复，不测试 CDC TX。
5. 按第二次提示停止标记并恢复目标 JTAG 引脚功能，再按回车。脚本撤销 DTR 后校验 SWD DPIDR，附着 JTAG 读取 Arm IDCODE，验证 JTAG 占用期间 START 被拒绝，释放 JTAG 后再核对 SWD DPIDR。最后在 DTR 为低时重新申请一次 SWO，要求获得新 ID，立即 RELEASE 并核对 CAPS 空闲。
6. 另跑一次不带 `--require-tail` 的手动采集，收到数据后暂停源，静默超过 3 秒再按 Ctrl+C，验证空尾包也能正常退出。

记录每轮请求与实际波特率、持续时间、总字节数、尾包字节数、最大空窗、SHA-256、DPIDR、IDCODE 和退出结果。只有退出码 0 且最后输出 PASS 才算该轮通过。任何 gap、framing、DMA 标志或协议不连续都会失败。

## 7. 中断与异常处理

- 看到 READY 后，手动测试按一次 Ctrl+C 会等当前 USB 收发完成，再 STOP、排空和 RELEASE。带 `--recover` 时仍会进入交互检查。定时测试提前中止会报告失败。
- 再按 Ctrl+C、在准备或恢复期间按 Ctrl+C，或发出 SIGTERM，脚本会取消后续测试。通信正常时先完成必要的排空和清理，再以 130 或 143 退出。等待用户输入时可以直接取消。强制杀进程无法保证清理。
- 数据校验失败或文件写入失败时，脚本会用已确认的 ID 直接 RELEASE，未排空的尾包不可恢复。收到成功但无法解析的 START 响应、互斥测试意外获得资源，或释放失败时，若 USB 帧仍同步且已确认 profile 6，会请求协议会话复位（Control `0x09`）。该操作丢弃旧采集，不重启设备。
- USB 断连、超时、短写、截断帧或 tag 不符时，脚本立即撤销本次身份确认，停止发送 vendor 命令。它不会重连、重发 READ 或猜测 RELEASE 是否成功。交互等待期间的断连会在下一次通信时发现。此时停止目标输出，确认同一探针后重新运行第 3 节。新 HELLO 会结束旧会话。
- 恢复模式退出时，脚本尝试将自己打开的 CDC 端口 DTR 拉低并关闭端口。DTR 操作失败时仍会尝试关闭，清理警告与原始故障分别输出。断连时不能从主机确认实际 DTR 电平。固件在 USB 会话失效时清除 DTR，普通协议会话复位保留 DTR。仅采集模式不会打开 CDC，也不会改变其他程序持有的 DTR。
