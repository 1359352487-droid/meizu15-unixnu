# Meizu 15 eMMC PIO transport preparation

This directory implements a polled CMD17 single-block read transport, native
MMC initialization/status command primitives, CMD8 EXT_CSD reads and a bounded
native-card enumeration sequence on an already prepared bus. It
is not registered with XNU and performs
no physical MMIO until a provider supplies callbacks. Passing model tests does
not prove the Meizu controller works.

Before connecting it to a controller, the provider must establish clocks,
regulators, reset state and pins. CMD17 additionally needs a selected card in
transfer state, 512-byte block length and correct capacity/addressing mode.
EXT_CSD needs native MMC transfer state and uses a fixed 512-byte register
transfer independently of the user-area sector size or known capacity.
The provider must serialize requests, enable
command/data status reporting, gate interrupt signals for polling, and provide
MMIO callbacks with correct widths, ordering, and an appropriate monotonic clock.
An error leaves recovery to the provider and invalidates the entire output,
including bytes read before a mid-transfer failure. Power-up sequencing,
controller recovery, power management, multiple blocks, DMA, GPT, XNU block-device
integration and writes are outside this transport.

The implementation checks command/data inhibit before issuing a request,
acknowledges only request-related W1C interrupt bits, rejects host/card errors,
handles block and byte addressing without overflow, and bounds polling even if
the supplied time source stops advancing. Except for BUSY/INVALID before a
request is issued, an error requires a recovered host/card state. The bounded polling fallback
does not prove the provider's delay/time implementation meets hardware timing.

`emmc_pio_command` accepts only CMD0/1/2/3/7/9/13/16 with command-specific
arguments. Response flags cannot be supplied by the caller. R3 deliberately
disables CRC/index checking and is not interpreted as an R1 status. R2 is
normalized most-significant word first using the standard SDHCI response layout;
providers must establish whether their controller has a response-layout quirk.
The four response words are committed only after success. CMD7 follows the
pinned native MMC reference's R1 selection and no-response deselection; callers
must separately establish ready/transfer state with CMD13 before reading data.
The interface exposes no programming, erase, partition-switch or high-speed
configuration command. CMD8 here means MMC SEND_EXT_CSD, not SD SEND_IF_COND.

`emmc_identify_card` runs CMD0 -> bounded CMD1 negotiation -> CID -> RCA ->
CSD -> card selection -> ready/transfer-state polling -> EXT_CSD -> a final
ready check. It publishes sector capacity and sector addressing only after
all gates succeed. Once an attempt starts, a failure invalidates the host's
capacity while leaving the caller's card-info output unchanged. Invalid
arguments perform no MMIO and leave the original host configuration intact.
Per-command timeouts remain unchanged; polling command attempts are limited
by their remaining stage budget. An iteration limit also bounds a stopped
time source. An initial BUSY before a command is issued can be retried in
the power/status loops; actual command/data errors require provider recovery.

Enumeration currently accepts sector-addressed native MMC with SPEC_VERS=4,
EXT_CSD revision>=3, compatible EXT_CSD structure, a selected user partition
and active 512-byte sectors. Known fields remain usable with a future EXT_CSD
revision. A selected boot/RPMB/GP partition, 4 KiB active data sectors or an
unknown layout is rejected, without changing partitions or guessing capacity.
The caller supplies the actual board-approved OCR voltage range and RCA,
establishes stable power/native pins (DAT3/nCS high), and sets a 100-400 kHz
identification clock before calling. No clock, power, reset-controller, bus
width, timing or persistent configuration is changed by this library.
CMD0 resets volatile card protocol state; it must not be issued on a bus in
use by another driver. No user-area programming or erase command is exposed.

The sequence and field meanings were checked against the separately pinned
MMC protocol sources in `protocol-reference.json`. These are reference facts,
not evidence that a Meizu board provider or actual card has been verified.
The host model executes the real command/PIO implementation, enforces ordering,
checks capacity publication, then reads the last valid block through CMD17.
It also covers invalid/unsupported formats, frozen/wrapping clocks, stage
budgets including command time, status transitions, host/card/data failures,
and C++ linkage to the C interfaces. Hardware validation is still required.

The command/EXT_CSD model additionally checks exact command encodings, golden
R2 response reconstruction, R3 OCR bits, initialization before capacity exists,
forbidden opcodes/arguments without MMIO, unchanged response output on error,
bounded frozen/wrapping-clock timeouts and EXT_CSD partial/error transfers.

Register meanings were checked against the public SDHCI register interface and
the pinned reference files below. The transport is newly written and does not
copy the platform driver's clock/regulator/DLL implementation:

- Reference repository: `LineageOS/android_kernel_qcom_sdm660`
- Reference commit: `af5601cec903cc8bb58a1f96f0742716af98b021`
- `drivers/mmc/host/sdhci.h` SHA256:
  `511df9defa0fdc168491b25b774c7b343df54df92ae46c57afce549ddf2b20a5`
- `drivers/mmc/host/sdhci-msm.c` SHA256:
  `435931a15e6c249f5275bf03ea744a0937214b8f9f59ad74a38526678467b9d8`

Host model verification:

```sh
cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined \
  -Ikernel/storage/emmc kernel/storage/emmc/emmc_pio.c \
  tests/emmc/test_emmc_pio.c -o $TMPDIR/test-emmc-pio
$TMPDIR/test-emmc-pio
```

The controller model verifies successful and simultaneous status events,
unaligned output and endian conversion, stale W1C clearing without consuming
card events, command/data/transfer timeouts, frozen and wrapping clocks,
command/data CRC errors, partial transfer errors, R1 errors, invalid requests
and byte-address overflow. It rejects unexpected register writes and checks
that the command is exactly CMD17 with read-only PIO configuration.


## 命令线和数据线的复位原语

emmc_sdhci_reset.h/c新增emmc_sdhci_reset_lines，供已供电、有接口时钟且独占访问的标准SDHCI控制器恢复使用。只对0x2f寄存器进行8位访问，允许CMD、DATA及两者组合（2、4、6），拒绝RESET_ALL。

发出复位前即废弃host.sectors和块寻址状态，成功只表示所请求复位位已清除，不能据此认为卡可读。参数错误、复位已忙及初读0xff不会发送复位，也不改host。复位超时或执行后错误保留容量失效状态；轮询有100ms上限和独立次数上限，应对冻结与回绕计时器。调用方须重新检查卡状态、板级恢复约束并枚举，才可恢复CMD17读取。

固定参考af5601ce的MSM驱动仍使用SDHCI标准复位入口，但控制器复位ALL会关卡总线电源，且存在CQE及厂商恢复处理。本模块不实现RESET_ALL、CQE或厂商复位变通；也不替代电源、时钟、引脚、总线宽度/时序、实际卡枚举或XNU块设备注册。尚未接入手机内核，不访问真实MMIO、不发送卡命令、不写存储。

测试覆盖真实8位回调顺序、邻接寄存器保持、复位位完成/不清除、读失败、迟到完成、冻结/回绕计时、容量失效及无效掩码，使用ASan/UBSan、C/C++链接和ARM64独立编译。模型通过不能报告本机控制器或介质已工作。


线复位模型现与真实emmc_pio.c联合链接：先用完整有效的PIO回调证明复位前读请求能够到达PRESENT_STATE，再检查复位成功、执行后错误、超时、冻结和回绕情形下，失效容量使CMD17读请求返回INVALID，输出、host和模型状态保持，且零PIO回调。此检查没有重新枚举或恢复卡就绪状态，也不属于真机介质验证。
